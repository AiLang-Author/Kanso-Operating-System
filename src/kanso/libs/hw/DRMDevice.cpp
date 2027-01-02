#include "DRMDevice.h"
#include "DeviceBroker.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

namespace kanso {
namespace {

const uint32_t kDpmsOn = 1u << 0;
const uint32_t kDpmsStandBy = 1u << 1;
const uint32_t kDpmsSuspend = 1u << 2;
const uint32_t kDpmsOff = 1u << 3;

DRMDisplayMode FromInfo(const drmModeModeInfo& info) {
	DRMDisplayMode mode;
	std::memset(&mode, 0, sizeof(mode));
	mode.clock_khz = info.clock;
	mode.h_display = info.hdisplay;
	mode.h_sync_start = info.hsync_start;
	mode.h_sync_end = info.hsync_end;
	mode.h_total = info.htotal;
	mode.v_display = info.vdisplay;
	mode.v_sync_start = info.vsync_start;
	mode.v_sync_end = info.vsync_end;
	mode.v_total = info.vtotal;
	mode.flags = info.flags;
	mode.preferred = (info.type & DRM_MODE_TYPE_PREFERRED) != 0;
	return mode;
}

drmModeModeInfo ToInfo(const DRMDisplayMode& mode) {
	drmModeModeInfo info;
	std::memset(&info, 0, sizeof(info));
	info.clock = mode.clock_khz;
	info.hdisplay = mode.h_display;
	info.hsync_start = mode.h_sync_start;
	info.hsync_end = mode.h_sync_end;
	info.htotal = mode.h_total;
	info.vdisplay = mode.v_display;
	info.vsync_start = mode.v_sync_start;
	info.vsync_end = mode.v_sync_end;
	info.vtotal = mode.v_total;
	info.flags = mode.flags;
	if (mode.preferred)
		info.type = DRM_MODE_TYPE_PREFERRED;
	info.vrefresh = 0;
	if (mode.h_total != 0 && mode.v_total != 0 && mode.clock_khz != 0) {
		uint64_t den = (uint64_t)mode.h_total * (uint64_t)mode.v_total;
		info.vrefresh = (uint32_t)(((uint64_t)mode.clock_khz * 1000ull) / den);
	}
	return info;
}

int ErrnoOf(int rc) {
	if (rc < 0)
		return rc;
	return -errno;
}

void ReadConnectorDpms(int fd, drmModeConnector* conn, uint32_t* prop,
	uint32_t* caps, uint32_t* dpms) {
	*prop = 0;
	*caps = 0;
	for (int p = 0; p < conn->count_props; p++) {
		drmModePropertyPtr propPtr = drmModeGetProperty(fd, conn->props[p]);
		if (propPtr != nullptr && std::strcmp(propPtr->name, "DPMS") == 0) {
			*prop = conn->props[p];
			*caps = kDpmsOn | kDpmsStandBy | kDpmsSuspend | kDpmsOff;
			uint64_t value = conn->prop_values[p];
			if (value == DRM_MODE_DPMS_STANDBY)
				*dpms = kDpmsStandBy;
			else if (value == DRM_MODE_DPMS_SUSPEND)
				*dpms = kDpmsSuspend;
			else if (value == DRM_MODE_DPMS_OFF)
				*dpms = kDpmsOff;
			else
				*dpms = kDpmsOn;
		}
		drmModeFreeProperty(propPtr);
	}
}

}  // namespace

void DRMDevice::FlipThunk(int fd, unsigned int sequence, unsigned int tvSec,
	unsigned int tvUsec, void* data) {
	(void)fd;
	(void)sequence;
	(void)tvSec;
	(void)tvUsec;
	if (data != nullptr)
		static_cast<DRMDevice*>(data)->OnFlip();
}

DRMDevice::DRMDevice()
	:
	fd_(-1),
	width_(0),
	height_(0),
	stride_(0),
	crtcIndex_(0),
	displayed_(0),
	target_(0),
	modeCount_(0),
	crtcId_(0),
	connId_(0),
	dpmsProp_(0),
	dpms_(kDpmsOn),
	dpmsCaps_(0),
	master_(false),
	flipSupported_(false),
	flipPending_(false),
	flipIgnore_(false),
	flipKind_(kFlipNone),
	flipTargetFb_(0),
	scanningFb_(0),
	dirtyUnsupported_(false),
	dirtyInvalidLogged_(false),
	flipLogged_(false),
	otherCount_(0),
	crtcIdCount_(0) {
	pthread_mutex_init(&flipLock_, nullptr);
	std::memset(driver_, 0, sizeof(driver_));
	std::memset(buf_, 0, sizeof(buf_));
	std::memset(import_, 0, sizeof(import_));
	std::memset(other_, 0, sizeof(other_));
	std::memset(crtcIds_, 0, sizeof(crtcIds_));
	std::memset(&current_, 0, sizeof(current_));
	std::memset(modes_, 0, sizeof(modes_));
}

DRMDevice::~DRMDevice() {
	Close();
	pthread_mutex_destroy(&flipLock_);
}

int DRMDevice::Open(const char* path) {
	Close();
	if (path == nullptr || path[0] == '\0')
		return -EINVAL;
	// Non-blocking so a second reader gets EAGAIN instead of sleeping in
	// read() after the first reader took the flip event.
	int fd = OpenDevice(path, O_RDWR | O_NONBLOCK);
	if (fd < 0)
		return fd;
	fd_ = fd;
	drmVersion* version = drmGetVersion(fd_);
	if (version != nullptr) {
		if (version->name != nullptr)
			std::snprintf(driver_, sizeof(driver_), "%s", version->name);
		drmFreeVersion(version);
	}
	if (driver_[0] == '\0')
		std::snprintf(driver_, sizeof(driver_), "drm");
	return 0;
}

void DRMDevice::Close() {
	if (fd_ < 0)
		return;
	DrainFlip(200);
	ReleaseImports();
	DestroyOthers();
	DestroyBuffers();
	if (master_) {
		drmDropMaster(fd_);
		master_ = false;
	}
	::close(fd_);
	fd_ = -1;
	width_ = 0;
	height_ = 0;
	stride_ = 0;
	modeCount_ = 0;
	flipSupported_ = false;
	flipPending_ = false;
	flipIgnore_ = false;
	flipKind_ = kFlipNone;
	flipTargetFb_ = 0;
	scanningFb_ = 0;
	dirtyUnsupported_ = false;
	dirtyInvalidLogged_ = false;
	std::memset(&current_, 0, sizeof(current_));
}

int DRMDevice::SetMaster() {
	if (fd_ < 0)
		return -EBADF;
	// The first opener is master already. A session process got this file
	// from PID 1, which sets master on it before the console comes back.
	if (drmIsMaster(fd_)) {
		master_ = true;
		return 0;
	}
	int rc = drmSetMaster(fd_);
	if (rc != 0)
		return ErrnoOf(rc);
	master_ = true;
	return 0;
}

int DRMDevice::DropMaster() {
	if (fd_ < 0)
		return -EBADF;
	if (!master_)
		return 0;
	// A flip still in flight completes on its own; take its event now so
	// displayed_ names the buffer that was on the CRTC.
	DrainFlip(200);
	int rc = drmDropMaster(fd_);
	// Linux 6.6 lets only the opener or root drop master. A session
	// process holds PID 1's file, and PID 1 drops master after the switch.
	if (rc != 0 && geteuid() == 0)
		return ErrnoOf(rc);
	master_ = false;
	return 0;
}

int DRMDevice::Reclaim() {
	if (fd_ < 0)
		return -EBADF;
	if (!master_)
		return -EPERM;
	if (current_.h_display == 0 || current_.v_display == 0)
		return -EINVAL;
	DrainFlip(0);
	uint32_t fb = scanningFb_;
	if (fb == 0) {
		if (displayed_ < 0 || displayed_ > 1 || buf_[displayed_].fb == 0)
			return -EINVAL;
		fb = buf_[displayed_].fb;
	}
	drmModeModeInfo info = ToInfo(current_);
	uint32_t conn = connId_;
	int rc = drmModeSetCrtc(fd_, crtcId_, fb, 0, 0, &conn, 1, &info);
	int err = rc != 0 ? ErrnoOf(rc) : 0;
	// The lock picture had these outputs too.
	for (int i = 0; i < otherCount_; i++)
		ShowOther(other_[i]);
	return err;
}

void DRMDevice::DestroyBuffer(Buf* buf) {
	if (buf->map != nullptr && buf->map != MAP_FAILED)
		munmap(buf->map, (size_t)buf->size);
	if (fd_ >= 0 && buf->fb != 0)
		drmModeRmFB(fd_, buf->fb);
	if (fd_ >= 0 && buf->handle != 0)
		drmModeDestroyDumbBuffer(fd_, buf->handle);
	std::memset(buf, 0, sizeof(*buf));
}

void DRMDevice::DestroyBuffers() {
	for (int i = 0; i < 2; i++)
		DestroyBuffer(&buf_[i]);
}

// On failure the caller destroys what out already holds.
int DRMDevice::CreateBuffer(uint32_t width, uint32_t height, Buf* out) {
	uint32_t handle = 0;
	uint32_t pitch = 0;
	uint64_t size = 0;
	int rc = drmModeCreateDumbBuffer(fd_, width, height, 32, 0, &handle,
		&pitch, &size);
	if (rc != 0)
		return ErrnoOf(rc);
	out->handle = handle;
	out->pitch = pitch;
	out->size = size;
	uint32_t handles[4] = { handle, 0, 0, 0 };
	uint32_t pitches[4] = { pitch, 0, 0, 0 };
	uint32_t offsets[4] = { 0, 0, 0, 0 };
	uint32_t fb = 0;
	rc = drmModeAddFB2(fd_, width, height, DRM_FORMAT_XRGB8888, handles,
		pitches, offsets, &fb, 0);
	if (rc != 0)
		return ErrnoOf(rc);
	out->fb = fb;
	uint64_t mapOff = 0;
	rc = drmModeMapDumbBuffer(fd_, handle, &mapOff);
	if (rc != 0)
		return ErrnoOf(rc);
	void* map = mmap(nullptr, (size_t)size, PROT_READ | PROT_WRITE,
		MAP_SHARED, fd_, (off_t)mapOff);
	if (map == MAP_FAILED)
		return -errno;
	out->map = map;
	std::memset(map, 0, (size_t)size);
	return 0;
}

int DRMDevice::CreateBuffers(uint32_t width, uint32_t height) {
	DestroyBuffers();
	for (int i = 0; i < 2; i++) {
		int rc = CreateBuffer(width, height, &buf_[i]);
		if (rc != 0)
			return rc;
	}
	if (buf_[0].pitch != buf_[1].pitch || buf_[0].pitch == 0)
		return -EINVAL;
	stride_ = (int)buf_[0].pitch;
	width_ = (int)width;
	height_ = (int)height;
	displayed_ = 0;
	target_ = 1;
	return 0;
}

void DRMDevice::FillBuffer(const Buf& buf, int width, int height,
	uint32_t color) {
	if (buf.map == nullptr)
		return;
	for (int y = 0; y < height; y++) {
		uint32_t* row = reinterpret_cast<uint32_t*>(
			static_cast<uint8_t*>(buf.map) + (size_t)y * buf.pitch);
		for (int x = 0; x < width; x++)
			row[x] = color;
	}
	// virtio-gpu shows new pixels only after this. A driver without the
	// call scans the buffer out directly.
	drmModeClip clip;
	clip.x1 = 0;
	clip.y1 = 0;
	clip.x2 = (unsigned short)width;
	clip.y2 = (unsigned short)height;
	drmModeDirtyFB(fd_, buf.fb, &clip, 1);
}

int DRMDevice::ShowOther(const Other& other) {
	drmModeModeInfo info = ToInfo(other.mode);
	uint32_t conn = other.conn;
	int rc = drmModeSetCrtc(fd_, other.crtc, other.buf.fb, 0, 0, &conn, 1,
		&info);
	return rc != 0 ? ErrnoOf(rc) : 0;
}

int DRMDevice::LightOthers(uint32_t color) {
	if (fd_ < 0 || !master_ || crtcId_ == 0)
		return 0;
	DestroyOthers();
	return LightNew(color);
}

bool DRMDevice::OutputConnected(int index) const {
	if (fd_ < 0 || index < -1 || index >= otherCount_)
		return false;
	drmModeConnector* conn = drmModeGetConnector(fd_,
		index < 0 ? connId_ : other_[index].conn);
	if (conn == nullptr)
		return false;
	bool connected = conn->connection == DRM_MODE_CONNECTED
		&& conn->count_modes > 0;
	drmModeFreeConnector(conn);
	return connected;
}

int DRMDevice::RelightOther(int index, uint32_t color) {
	if (fd_ < 0 || index < 0 || index >= otherCount_)
		return -EINVAL;
	if (!master_)
		return -EPERM;
	Other& other = other_[index];
	drmModeConnector* conn = drmModeGetConnector(fd_, other.conn);
	if (conn == nullptr)
		return -ENODEV;
	if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes <= 0) {
		drmModeFreeConnector(conn);
		return -ENODEV;
	}
	// the mode it had, if this monitor can do that
	int pick = -1;
	int pref = 0;
	for (int m = conn->count_modes - 1; m >= 0; m--) {
		DRMDisplayMode mode = FromInfo(conn->modes[m]);
		if (mode.h_display == other.mode.h_display
			&& mode.v_display == other.mode.v_display
			&& mode.clock_khz == other.mode.clock_khz)
			pick = m;
		if (conn->modes[m].type & DRM_MODE_TYPE_PREFERRED)
			pref = m;
	}
	Other next = other;
	next.mode = FromInfo(conn->modes[pick >= 0 ? pick : pref]);
	drmModeFreeConnector(conn);

	std::memset(&next.buf, 0, sizeof(next.buf));
	int rc = CreateBuffer(next.mode.h_display, next.mode.v_display, &next.buf);
	if (rc == 0) {
		FillBuffer(next.buf, next.mode.h_display, next.mode.v_display, color);
		rc = ShowOther(next);
	}
	if (rc != 0) {
		DestroyBuffer(&next.buf);
		return rc;
	}
	DestroyBuffer(&other.buf);
	other = next;
	return 0;
}

void DRMDevice::RefreshModes() {
	drmModeConnector* conn = fd_ >= 0 ? drmModeGetConnector(fd_, connId_)
		: nullptr;
	if (conn == nullptr)
		return;
	if (conn->count_modes > 0) {
		modeCount_ = 0;
		const int room = (int)(sizeof(modes_) / sizeof(modes_[0]));
		for (int m = 0; m < conn->count_modes && modeCount_ < room; m++)
			modes_[modeCount_++] = FromInfo(conn->modes[m]);
	}
	drmModeFreeConnector(conn);
}

int DRMDevice::LightNew(uint32_t color) {
	if (fd_ < 0 || !master_ || crtcId_ == 0)
		return otherCount_;
	drmModeRes* res = drmModeGetResources(fd_);
	if (res == nullptr)
		return otherCount_;
	for (int i = 0; i < res->count_connectors && otherCount_ < kOtherCount;
			i++) {
		bool known = res->connectors[i] == connId_;
		for (int o = 0; o < otherCount_; o++)
			known |= other_[o].conn == res->connectors[i];
		if (known)
			continue;
		drmModeConnector* conn = drmModeGetConnector(fd_, res->connectors[i]);
		if (conn == nullptr)
			continue;
		if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes <= 0) {
			drmModeFreeConnector(conn);
			continue;
		}
		int pref = 0;
		for (int m = 0; m < conn->count_modes; m++) {
			if (conn->modes[m].type & DRM_MODE_TYPE_PREFERRED) {
				pref = m;
				break;
			}
		}
		DRMDisplayMode mode = FromInfo(conn->modes[pref]);
		// The mode it is running now wins, as it does in Modeset.
		drmModeEncoder* now = conn->encoder_id != 0
			? drmModeGetEncoder(fd_, conn->encoder_id) : nullptr;
		if (now != nullptr && now->crtc_id != 0) {
			drmModeCrtc* running = drmModeGetCrtc(fd_, now->crtc_id);
			if (running != nullptr && running->mode_valid)
				mode = FromInfo(running->mode);
			drmModeFreeCrtc(running);
		}
		drmModeFreeEncoder(now);
		// A CRTC that one of its encoders can drive and no output here has.
		uint32_t crtc = 0;
		for (int e = 0; e < conn->count_encoders && crtc == 0; e++) {
			drmModeEncoder* enc = drmModeGetEncoder(fd_, conn->encoders[e]);
			if (enc == nullptr)
				continue;
			for (int c = 0; c < crtcIdCount_ && crtc == 0; c++) {
				if ((enc->possible_crtcs & (1u << c)) == 0
					|| crtcIds_[c] == crtcId_)
					continue;
				bool taken = false;
				for (int o = 0; o < otherCount_; o++)
					taken |= other_[o].crtc == crtcIds_[c];
				if (!taken)
					crtc = crtcIds_[c];
			}
			drmModeFreeEncoder(enc);
		}
		Other other;
		std::memset(&other, 0, sizeof(other));
		other.conn = conn->connector_id;
		other.crtc = crtc;
		other.mode = mode;
		uint32_t caps = 0;
		uint32_t dpms = 0;
		ReadConnectorDpms(fd_, conn, &other.dpmsProp, &caps, &dpms);
		drmModeFreeConnector(conn);

		int rc = crtc == 0 ? -ENOSPC
			: CreateBuffer(other.mode.h_display, other.mode.v_display,
				&other.buf);
		if (rc == 0)
			rc = ShowOther(other);
		if (rc != 0) {
			std::fprintf(stderr, "kms: output %u: %s\n", other.conn,
				std::strerror(-rc));
			DestroyBuffer(&other.buf);
			continue;
		}
		FillBuffer(other.buf, other.mode.h_display, other.mode.v_display,
			color);
		std::fprintf(stderr, "kms: output %u: %ux%u\n", other.conn,
			other.mode.h_display, other.mode.v_display);
		other_[otherCount_++] = other;
	}
	drmModeFreeResources(res);
	return otherCount_;
}

void DRMDevice::FillOthers(uint32_t color) {
	for (int i = 0; i < otherCount_; i++) {
		FillBuffer(other_[i].buf, other_[i].mode.h_display,
			other_[i].mode.v_display, color);
	}
}

bool DRMDevice::OutputName(int index, char* id, size_t idSize, char* label,
	size_t labelSize) const {
	if (fd_ < 0 || index < -1 || index >= otherCount_)
		return false;
	drmModeConnector* conn = drmModeGetConnectorCurrent(fd_,
		index < 0 ? connId_ : other_[index].conn);
	if (conn == nullptr)
		return false;
	const char* type = drmModeGetConnectorTypeName(conn->connector_type);
	std::snprintf(id, idSize, "%s-%u", type != nullptr ? type : "Output",
		conn->connector_type_id);
	std::snprintf(label, labelSize, "%s", id);

	for (int i = 0; i < conn->count_props; i++) {
		drmModePropertyRes* prop = drmModeGetProperty(fd_, conn->props[i]);
		if (prop == nullptr)
			continue;
		bool found = std::strcmp(prop->name, "EDID") == 0;
		drmModeFreeProperty(prop);
		if (!found)
			continue;

		drmModePropertyBlobRes* blob = conn->prop_values[i] != 0
			? drmModeGetPropertyBlob(fd_, (uint32_t)conn->prop_values[i])
			: nullptr;
		if (blob != nullptr && blob->length >= 128) {
			const unsigned char* e = (const unsigned char*)blob->data;
			unsigned make = (e[8] << 8) | e[9];
			unsigned long serial = e[12] | (e[13] << 8) | (e[14] << 16)
				| ((unsigned long)e[15] << 24);
			char maker[4] = {(char)('@' + ((make >> 10) & 31)),
				(char)('@' + ((make >> 5) & 31)), (char)('@' + (make & 31)),
				0};
			std::snprintf(id, idSize, "%s-%04x-%08lx", maker,
				e[10] | (e[11] << 8), serial);
			for (int at = 54; at <= 108; at += 18) {
				// descriptor 0xfc is the name, ended by a line feed
				if (e[at] != 0 || e[at + 1] != 0 || e[at + 3] != 0xfc)
					continue;
				char name[14];
				int length = 0;
				while (length < 13 && e[at + 5 + length] >= 0x20
					&& e[at + 5 + length] < 0x7f) {
					name[length] = (char)e[at + 5 + length];
					length++;
				}
				while (length > 0 && name[length - 1] == ' ')
					length--;
				name[length] = 0;
				if (length > 0)
					std::snprintf(label, labelSize, "%s", name);
			}
		}
		if (blob != nullptr)
			drmModeFreePropertyBlob(blob);
		break;
	}
	drmModeFreeConnector(conn);
	return true;
}

bool DRMDevice::OutputSize(int index, int* width, int* height) const {
	if (fd_ < 0 || index < -1 || index >= otherCount_)
		return false;
	drmModeConnector* conn = drmModeGetConnectorCurrent(fd_,
		index < 0 ? connId_ : other_[index].conn);
	if (conn == nullptr)
		return false;
	*width = (int)conn->mmWidth;
	*height = (int)conn->mmHeight;
	drmModeFreeConnector(conn);
	return *width > 0 && *height > 0;
}

bool DRMDevice::OtherMode(int index, DRMDisplayMode* out) const {
	if (index < 0 || index >= otherCount_ || out == nullptr)
		return false;
	*out = other_[index].mode;
	return true;
}

void* DRMDevice::OtherPixels(int index) const {
	return index >= 0 && index < otherCount_ ? other_[index].buf.map : nullptr;
}

int DRMDevice::OtherStride(int index) const {
	return index >= 0 && index < otherCount_
		? (int)other_[index].buf.pitch : 0;
}

void DRMDevice::PublishOther(int index, int x, int y, int right, int bottom) {
	if (fd_ < 0 || index < 0 || index >= otherCount_)
		return;
	const Other& other = other_[index];
	if (x < 0)
		x = 0;
	if (y < 0)
		y = 0;
	if (right >= other.mode.h_display)
		right = other.mode.h_display - 1;
	if (bottom >= other.mode.v_display)
		bottom = other.mode.v_display - 1;
	if (x > right || y > bottom)
		return;
	drmModeClip clip;
	clip.x1 = (unsigned short)x;
	clip.y1 = (unsigned short)y;
	clip.x2 = (unsigned short)(right + 1);
	clip.y2 = (unsigned short)(bottom + 1);
	drmModeDirtyFB(fd_, other.buf.fb, &clip, 1);
}

void DRMDevice::FillOwn(uint32_t color) {
	for (int i = 0; i < 2; i++)
		FillBuffer(buf_[i], width_, height_, color);
}

void DRMDevice::DestroyOthers() {
	for (int i = 0; i < otherCount_; i++)
		DestroyBuffer(&other_[i].buf);
	otherCount_ = 0;
}

int DRMDevice::ApplyMode(const DRMDisplayMode& mode, bool probeFlip) {
	if (fd_ < 0)
		return -EBADF;
	if (mode.h_display == 0 || mode.v_display == 0)
		return -EINVAL;

	Buf saved[2];
	std::memcpy(saved, buf_, sizeof(saved));
	int savedW = width_;
	int savedH = height_;
	int savedStride = stride_;
	std::memset(buf_, 0, sizeof(buf_));
	int rc = CreateBuffers(mode.h_display, mode.v_display);
	if (rc != 0) {
		DestroyBuffers();
		std::memcpy(buf_, saved, sizeof(saved));
		width_ = savedW;
		height_ = savedH;
		stride_ = savedStride;
		return rc;
	}

	drmModeModeInfo info = ToInfo(mode);
	uint32_t conn = connId_;
	rc = drmModeSetCrtc(fd_, crtcId_, buf_[0].fb, 0, 0, &conn, 1, &info);
	if (rc != 0) {
		DestroyBuffers();
		std::memcpy(buf_, saved, sizeof(saved));
		width_ = savedW;
		height_ = savedH;
		stride_ = savedStride;
		return ErrnoOf(rc);
	}

	// The previous scanout buffers are no longer on the CRTC.
	Buf drop[2];
	std::memcpy(drop, saved, sizeof(saved));
	std::memcpy(saved, buf_, sizeof(saved));
	std::memcpy(buf_, drop, sizeof(drop));
	DestroyBuffers();
	std::memcpy(buf_, saved, sizeof(saved));

	displayed_ = 0;
	target_ = 1;
	flipSupported_ = false;
	flipPending_ = false;
	flipKind_ = kFlipNone;
	flipTargetFb_ = 0;
	// SetCrtc is now showing the new dumb buffer. An imported framebuffer
	// is no longer scanning, and its slot stays until ReleaseScanout.
	scanningFb_ = 0;
	current_ = mode;
	if (!probeFlip)
		return 0;

	rc = drmModePageFlip(fd_, crtcId_, buf_[1].fb, DRM_MODE_PAGE_FLIP_EVENT,
		this);
	if (rc != 0) {
		if (!flipLogged_) {
			std::fprintf(stderr, "kms: page flip unavailable (%s); writing the displayed buffer\n",
				std::strerror(-ErrnoOf(rc)));
			flipLogged_ = true;
		}
		target_ = displayed_;
		return 0;
	}
	flipPending_ = true;
	flipIgnore_ = false;
	flipKind_ = kFlipDumb;
	flipTargetFb_ = buf_[1].fb;
	DrainFlip(2000);
	if (flipPending_) {
		// The ioctl was accepted, so the CRTC is on buffer 1 (or will be).
		// A late event must not swap again.
		if (!flipLogged_) {
			std::fprintf(stderr, "kms: page flip did not complete; writing the displayed buffer\n");
			flipLogged_ = true;
		}
		flipIgnore_ = true;
		flipPending_ = false;
		flipSupported_ = false;
		displayed_ = 1;
		target_ = 1;
		flipKind_ = kFlipNone;
		flipTargetFb_ = 0;
		return 0;
	}
	flipSupported_ = true;
	return 0;
}

int DRMDevice::Modeset() {
	if (fd_ < 0)
		return -EBADF;
	drmModeRes* res = drmModeGetResources(fd_);
	if (res == nullptr)
		return -errno;

	crtcIdCount_ = 0;
	for (int i = 0; i < res->count_crtcs && crtcIdCount_ < 16; i++)
		crtcIds_[crtcIdCount_++] = res->crtcs[i];

	int chosen = -1;
	DRMDisplayMode chosenMode;
	std::memset(&chosenMode, 0, sizeof(chosenMode));
	uint32_t chosenCrtc = 0;
	uint32_t chosenConn = 0;
	bool active = false;

	for (int i = 0; i < res->count_connectors; i++) {
		drmModeConnector* conn = drmModeGetConnector(fd_, res->connectors[i]);
		if (conn == nullptr)
			continue;
		if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes <= 0
			|| conn->count_encoders <= 0) {
			drmModeFreeConnector(conn);
			continue;
		}
		uint32_t encId = conn->encoder_id != 0 ? conn->encoder_id
			: conn->encoders[0];
		drmModeEncoder* enc = drmModeGetEncoder(fd_, encId);
		if (enc == nullptr) {
			drmModeFreeConnector(conn);
			continue;
		}
		if (enc->crtc_id != 0) {
			drmModeCrtc* crtc = drmModeGetCrtc(fd_, enc->crtc_id);
			if (crtc != nullptr && crtc->mode_valid) {
				chosenMode = FromInfo(crtc->mode);
				chosenCrtc = enc->crtc_id;
				chosenConn = conn->connector_id;
				active = true;
				modeCount_ = 0;
				for (int m = 0; m < conn->count_modes && modeCount_ < 64; m++)
					modes_[modeCount_++] = FromInfo(conn->modes[m]);
				ReadConnectorDpms(fd_, conn, &dpmsProp_, &dpmsCaps_, &dpms_);
				drmModeFreeCrtc(crtc);
				drmModeFreeEncoder(enc);
				drmModeFreeConnector(conn);
				chosen = i;
				break;
			}
			drmModeFreeCrtc(crtc);
		}
		if (!active) {
			int pref = 0;
			for (int m = 0; m < conn->count_modes; m++) {
				if (conn->modes[m].type & DRM_MODE_TYPE_PREFERRED) {
					pref = m;
					break;
				}
			}
			uint32_t crtc = 0;
			for (int c = 0; c < crtcIdCount_; c++) {
				if (enc->possible_crtcs & (1u << c)) {
					crtc = crtcIds_[c];
					break;
				}
			}
			// First connected output only. A later connector must not
			// replace it. An already-active CRTC above still wins.
			if (crtc != 0 && chosen < 0) {
				chosenMode = FromInfo(conn->modes[pref]);
				chosenCrtc = crtc;
				chosenConn = conn->connector_id;
				modeCount_ = 0;
				for (int m = 0; m < conn->count_modes && modeCount_ < 64; m++)
					modes_[modeCount_++] = FromInfo(conn->modes[m]);
				ReadConnectorDpms(fd_, conn, &dpmsProp_, &dpmsCaps_, &dpms_);
				chosen = i;
			}
		}
		drmModeFreeEncoder(enc);
		drmModeFreeConnector(conn);
		if (active)
			break;
	}
	drmModeFreeResources(res);
	if (chosen < 0 || chosenCrtc == 0)
		return -ENODEV;

	connId_ = chosenConn;
	crtcId_ = chosenCrtc;
	crtcIndex_ = 0;
	for (int i = 0; i < crtcIdCount_; i++) {
		if (crtcIds_[i] == crtcId_) {
			crtcIndex_ = i;
			break;
		}
	}
	return ApplyMode(chosenMode, true);
}

int DRMDevice::SetMode(uint16_t width, uint16_t height, uint32_t clockKhz) {
	int match = -1;
	uint32_t bestDelta = 0xffffffffu;
	for (int i = 0; i < modeCount_; i++) {
		if (modes_[i].h_display != width || modes_[i].v_display != height)
			continue;
		uint32_t delta = modes_[i].clock_khz > clockKhz
			? modes_[i].clock_khz - clockKhz
			: clockKhz - modes_[i].clock_khz;
		if (clockKhz == 0)
			delta = modes_[i].preferred ? 0 : 1;
		if (match < 0 || delta < bestDelta) {
			match = i;
			bestDelta = delta;
		}
	}
	if (match < 0)
		return -EINVAL;
	int oldW = width_;
	int oldH = height_;
	int oldStride = stride_;
	int rc = ApplyMode(modes_[match], true);
	if (rc != 0) {
		width_ = oldW;
		height_ = oldH;
		stride_ = oldStride;
	}
	return rc;
}

void* DRMDevice::Displayed() const {
	if (displayed_ < 0 || displayed_ > 1)
		return nullptr;
	return buf_[displayed_].map;
}

void* DRMDevice::Target() const {
	int which = flipSupported_ ? target_ : displayed_;
	if (which < 0 || which > 1)
		return nullptr;
	return buf_[which].map;
}

int DRMDevice::ExportDisplayedFd() const {
	if (fd_ < 0 || displayed_ < 0 || displayed_ > 1)
		return -1;
	uint32_t handle = buf_[displayed_].handle;
	if (handle == 0)
		return -1;
	int dmabuf = -1;
	int rc = drmPrimeHandleToFD(fd_, handle, DRM_CLOEXEC | DRM_RDWR, &dmabuf);
	if (rc != 0)
		return -1;
	return dmabuf;
}

int DRMDevice::DisplayedStride() const {
	if (displayed_ < 0 || displayed_ > 1)
		return 0;
	return (int)buf_[displayed_].pitch;
}

uint64_t DRMDevice::DisplayedSize() const {
	if (displayed_ < 0 || displayed_ > 1)
		return 0;
	return buf_[displayed_].size;
}

void DRMDevice::OnFlip() {
	if (flipIgnore_) {
		// A probe that timed out already chose the buffer the ioctl
		// targeted. Do not swap again when that event finally arrives.
		flipIgnore_ = false;
		flipKind_ = kFlipNone;
		flipTargetFb_ = 0;
		return;
	}
	flipPending_ = false;
	if (flipKind_ == kFlipImport) {
		scanningFb_ = flipTargetFb_;
		flipKind_ = kFlipNone;
		flipTargetFb_ = 0;
		return;
	}
	if (flipKind_ == kFlipRestore) {
		scanningFb_ = 0;
		flipKind_ = kFlipNone;
		flipTargetFb_ = 0;
		return;
	}
	int previous = displayed_;
	displayed_ = target_;
	target_ = previous;
	flipKind_ = kFlipNone;
	flipTargetFb_ = 0;
}

void DRMDevice::DrainFlip(int timeoutMs) {
	if (fd_ < 0)
		return;
	pthread_mutex_lock(&flipLock_);
	if (!flipPending_ && !flipIgnore_) {
		pthread_mutex_unlock(&flipLock_);
		return;
	}
	struct pollfd pfd;
	pfd.fd = fd_;
	pfd.events = POLLIN;
	pfd.revents = 0;
	int rc = ::poll(&pfd, 1, timeoutMs);
	if (rc > 0) {
		drmEventContext ev;
		std::memset(&ev, 0, sizeof(ev));
		ev.version = 2;
		ev.page_flip_handler = FlipThunk;
		drmHandleEvent(fd_, &ev);
	}
	pthread_mutex_unlock(&flipLock_);
}

void DRMDevice::MarkDirty(int which, int x, int y, int right, int bottom) {
	if (dirtyUnsupported_ || fd_ < 0 || which < 0 || which > 1)
		return;
	if (buf_[which].fb == 0)
		return;
	if (x < 0)
		x = 0;
	if (y < 0)
		y = 0;
	if (right >= width_)
		right = width_ - 1;
	if (bottom >= height_)
		bottom = height_ - 1;
	if (right < x || bottom < y)
		return;
	drmModeClip clip;
	clip.x1 = (unsigned short)x;
	clip.y1 = (unsigned short)y;
	clip.x2 = (unsigned short)(right + 1);
	clip.y2 = (unsigned short)(bottom + 1);
	int rc = drmModeDirtyFB(fd_, buf_[which].fb, &clip, 1);
	// EINVAL is a bad clip, not "this driver has no dirty ioctl". One bad
	// request must not stop later updates on virtio-gpu.
	if (rc == -ENOSYS || rc == -EOPNOTSUPP) {
		dirtyUnsupported_ = true;
		return;
	}
	if (rc == -EINVAL && !dirtyInvalidLogged_) {
		std::fprintf(stderr, "kms: drmModeDirtyFB: %s\n", std::strerror(EINVAL));
		dirtyInvalidLogged_ = true;
	}
}

void DRMDevice::CopyBuffer(int from, int to) {
	if (from == to || buf_[from].map == nullptr || buf_[to].map == nullptr)
		return;
	size_t n = (size_t)stride_ * (size_t)height_;
	if (n > buf_[from].size || n > buf_[to].size)
		return;
	std::memcpy(buf_[to].map, buf_[from].map, n);
}

int DRMDevice::Publish(int x, int y, int right, int bottom) {
	if (fd_ < 0)
		return -EBADF;
	// -EBUSY would make the desktop retry this present and spin while an
	// imported framebuffer is scanning. Refuse it instead.
	if (scanningFb_ != 0)
		return -EPERM;
	int which = flipSupported_ ? target_ : displayed_;
	MarkDirty(which, x, y, right, bottom);
	if (!flipSupported_)
		return 0;
	if (flipPending_)
		return -EBUSY;
	int rc = drmModePageFlip(fd_, crtcId_, buf_[target_].fb,
		DRM_MODE_PAGE_FLIP_EVENT, this);
	if (rc == 0) {
		flipPending_ = true;
		flipKind_ = kFlipDumb;
		flipTargetFb_ = buf_[target_].fb;
		return 0;
	}
	// EBUSY rejects this request. No flip-complete event is queued for it.
	// The flip already in flight still owns the event; the caller keeps the
	// damage and submits it when that event arrives.
	if (rc == -EBUSY)
		return -EBUSY;
	if (rc == -EOPNOTSUPP || rc == -EINVAL || rc == -ENOSYS) {
		if (!flipLogged_) {
			std::fprintf(stderr, "kms: page flip rejected (%s); writing the displayed buffer\n",
				std::strerror(-rc));
			flipLogged_ = true;
		}
		flipSupported_ = false;
		if (target_ != displayed_) {
			CopyBuffer(target_, displayed_);
			MarkDirty(displayed_, 0, 0, width_ - 1, height_ - 1);
		}
		target_ = displayed_;
		return 0;
	}
	return rc;
}

int DRMDevice::WaitVBlank() {
	if (fd_ < 0)
		return -EBADF;
	drmVBlank vbl;
	std::memset(&vbl, 0, sizeof(vbl));
	unsigned type = DRM_VBLANK_RELATIVE;
	if (crtcIndex_ == 1)
		type |= DRM_VBLANK_SECONDARY;
	else if (crtcIndex_ >= 2)
		type |= (unsigned)crtcIndex_ << DRM_VBLANK_HIGH_CRTC_SHIFT;
	vbl.request.type = (drmVBlankSeqType)type;
	vbl.request.sequence = 1;
	int rc = drmWaitVBlank(fd_, &vbl);
	if (rc != 0)
		return ErrnoOf(rc);
	return 0;
}

int DRMDevice::SetDPMS(uint32_t kansoBits) {
	if (fd_ < 0)
		return -EBADF;
	if (dpmsProp_ == 0)
		return -ENOTSUP;
	uint64_t value = DRM_MODE_DPMS_ON;
	if (kansoBits & kDpmsOff)
		value = DRM_MODE_DPMS_OFF;
	else if (kansoBits & kDpmsSuspend)
		value = DRM_MODE_DPMS_SUSPEND;
	else if (kansoBits & kDpmsStandBy)
		value = DRM_MODE_DPMS_STANDBY;
	for (int i = 0; i < otherCount_; i++) {
		if (other_[i].dpmsProp != 0) {
			drmModeConnectorSetProperty(fd_, other_[i].conn,
				other_[i].dpmsProp, value);
		}
	}
	int rc = drmModeConnectorSetProperty(fd_, connId_, dpmsProp_, value);
	if (rc != 0)
		return ErrnoOf(rc);
	if (value == DRM_MODE_DPMS_OFF)
		dpms_ = kDpmsOff;
	else if (value == DRM_MODE_DPMS_SUSPEND)
		dpms_ = kDpmsSuspend;
	else if (value == DRM_MODE_DPMS_STANDBY)
		dpms_ = kDpmsStandBy;
	else
		dpms_ = kDpmsOn;
	return 0;
}

bool DRMDevice::ModeAt(int index, DRMDisplayMode* out) const {
	if (out == nullptr || index < 0 || index >= modeCount_)
		return false;
	*out = modes_[index];
	return true;
}

bool DRMDevice::CurrentMode(DRMDisplayMode* out) const {
	if (out == nullptr || current_.h_display == 0 || current_.v_display == 0)
		return false;
	*out = current_;
	return true;
}

void DRMDevice::ReleaseImports() {
	for (int i = 0; i < kImportCount; i++) {
		if (fd_ >= 0 && import_[i].fb != 0)
			drmModeRmFB(fd_, import_[i].fb);
		if (fd_ >= 0 && import_[i].handle != 0)
			drmCloseBufferHandle(fd_, import_[i].handle);
		import_[i].handle = 0;
		import_[i].fb = 0;
		import_[i].width = 0;
		import_[i].height = 0;
		import_[i].pitch = 0;
	}
	scanningFb_ = 0;
}

bool DRMDevice::HandleInUse(uint32_t handle) const {
	if (handle == 0)
		return false;
	for (int i = 0; i < 2; i++) {
		if (buf_[i].handle == handle)
			return true;
	}
	for (int i = 0; i < kImportCount; i++) {
		if (import_[i].handle == handle)
			return true;
	}
	return false;
}

int DRMDevice::FreeImport() const {
	for (int i = 0; i < kImportCount; i++) {
		if (import_[i].handle == 0 && import_[i].fb == 0)
			return i;
	}
	return -1;
}

DRMDevice::Import* DRMDevice::FindImport(uint32_t fb) {
	if (fb == 0)
		return nullptr;
	for (int i = 0; i < kImportCount; i++) {
		if (import_[i].fb == fb)
			return &import_[i];
	}
	return nullptr;
}

int DRMDevice::ImportScanout(int dmabuf, uint32_t width, uint32_t height,
	uint32_t stride, uint32_t format, uint32_t* fb) {
	if (fd_ < 0)
		return -EBADF;
	if (dmabuf < 0 || fb == nullptr)
		return -EINVAL;
	if (width == 0 || height == 0 || width > (0xffffffffu / 4u))
		return -EINVAL;
	if (stride < width * 4u)
		return -EINVAL;
	if (width_ != 0
		&& ((uint32_t)width_ != width || (uint32_t)height_ != height))
		return -EINVAL;
	if (format == 0)
		format = DRM_FORMAT_XRGB8888;
	if (format != DRM_FORMAT_XRGB8888 && format != DRM_FORMAT_ARGB8888)
		return -EINVAL;
	int slotIndex = FreeImport();
	if (slotIndex < 0)
		return -ENOSPC;

	// The caller's dma-buf stays open. The GEM handle is this fd's own
	// name for that buffer, and it is not reference-counted: the same
	// buffer imported again returns the same handle and must not be closed.
	uint32_t handle = 0;
	int rc = drmPrimeFDToHandle(fd_, dmabuf, &handle);
	if (rc != 0)
		return ErrnoOf(rc);
	if (handle == 0)
		return -EINVAL;
	if (HandleInUse(handle))
		return -EEXIST;

	uint32_t handles[4] = { handle, 0, 0, 0 };
	uint32_t pitches[4] = { stride, 0, 0, 0 };
	uint32_t offsets[4] = { 0, 0, 0, 0 };
	uint32_t id = 0;
	rc = drmModeAddFB2(fd_, width, height, format, handles, pitches, offsets,
		&id, 0);
	if (rc != 0 || id == 0) {
		drmCloseBufferHandle(fd_, handle);
		if (rc != 0)
			return ErrnoOf(rc);
		return -EINVAL;
	}

	Import* slot = &import_[slotIndex];
	slot->handle = handle;
	slot->fb = id;
	slot->width = width;
	slot->height = height;
	slot->pitch = stride;
	*fb = id;
	return 0;
}

int DRMDevice::ShowScanout(uint32_t fb) {
	if (fd_ < 0)
		return -EBADF;
	Import* slot = FindImport(fb);
	if (slot == nullptr)
		return -ENOENT;
	if (width_ != 0 && (slot->width != (uint32_t)width_
		|| slot->height != (uint32_t)height_))
		return -EINVAL;
	// Master and the page-flip probe are required. A non-master fd must
	// return before any ioctl that could change the CRTC.
	if (!master_)
		return -EPERM;
	if (!flipSupported_)
		return -ENOTSUP;
	if (flipPending_)
		return -EBUSY;
	if (scanningFb_ == fb)
		return 0;
	int rc = drmModePageFlip(fd_, crtcId_, fb, DRM_MODE_PAGE_FLIP_EVENT, this);
	if (rc == 0) {
		flipPending_ = true;
		flipKind_ = kFlipImport;
		flipTargetFb_ = fb;
		return 0;
	}
	if (rc == -EBUSY)
		return -EBUSY;
	return rc;
}

int DRMDevice::HideScanout() {
	if (fd_ < 0)
		return -EBADF;
	if (!master_)
		return -EPERM;
	if (!flipSupported_)
		return -ENOTSUP;
	if (flipPending_)
		return -EBUSY;
	if (scanningFb_ == 0)
		return 0;
	if (displayed_ < 0 || displayed_ > 1 || buf_[displayed_].fb == 0)
		return -EINVAL;
	int rc = drmModePageFlip(fd_, crtcId_, buf_[displayed_].fb,
		DRM_MODE_PAGE_FLIP_EVENT, this);
	if (rc == 0) {
		flipPending_ = true;
		flipKind_ = kFlipRestore;
		flipTargetFb_ = buf_[displayed_].fb;
		return 0;
	}
	if (rc == -EBUSY)
		return -EBUSY;
	return rc;
}

int DRMDevice::ReleaseScanout(uint32_t fb) {
	if (fd_ < 0)
		return -EBADF;
	Import* slot = FindImport(fb);
	if (slot == nullptr)
		return -ENOENT;
	if (scanningFb_ == fb || (flipPending_ && flipTargetFb_ == fb))
		return -EBUSY;
	int rc = drmModeRmFB(fd_, slot->fb);
	if (rc != 0)
		return ErrnoOf(rc);
	uint32_t handle = slot->handle;
	slot->handle = 0;
	slot->fb = 0;
	slot->width = 0;
	slot->height = 0;
	slot->pitch = 0;
	if (handle != 0) {
		rc = drmCloseBufferHandle(fd_, handle);
		if (rc != 0)
			return ErrnoOf(rc);
	}
	return 0;
}

bool DRMDevice::ScanningImported() const {
	return scanningFb_ != 0 || flipKind_ == kFlipImport
		|| flipKind_ == kFlipRestore;
}

}  // namespace kanso
