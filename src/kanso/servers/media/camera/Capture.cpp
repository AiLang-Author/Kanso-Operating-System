#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "Capture.h"
#include "UsbIds.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <jpeglib.h>
#include <poll.h>
#include <setjmp.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace kanso {
namespace camera {

namespace {

int
xioctl(int fd, unsigned long request, void* arg)
{
	for (;;) {
		int rc = ioctl(fd, request, arg);
		if (rc == 0 || errno != EINTR)
			return rc;
	}
}

uint32_t
fps_from(uint32_t numerator, uint32_t denominator)
{
	if (numerator == 0 || denominator == 0)
		return 0;
	uint64_t fps = (static_cast<uint64_t>(denominator) + numerator / 2)
		/ numerator;
	if (fps == 0)
		return 1;
	if (fps > 240)
		return 240;
	return static_cast<uint32_t>(fps);
}

void
copy_token(const char* src, size_t srcCap, char* dest, size_t destCap)
{
	size_t n = 0;
	size_t limit = srcCap;
	if (limit > 256)
		limit = 256;
	for (size_t i = 0; i < limit && src[i] != '\0' && n + 1 < destCap; i++) {
		unsigned char c = static_cast<unsigned char>(src[i]);
		if (c <= 0x20 || c >= 0x7f)
			continue;
		dest[n++] = static_cast<char>(c);
	}
	dest[n] = '\0';
}

void
copy_name(const char* src, size_t srcCap, std::string* dest)
{
	dest->clear();
	size_t limit = srcCap;
	if (limit > 128)
		limit = 128;
	for (size_t i = 0; i < limit && src[i] != '\0'; i++) {
		unsigned char c = static_cast<unsigned char>(src[i]);
		if (c < 0x20 || c == 0x7f)
			dest->push_back(' ');
		else
			dest->push_back(static_cast<char>(c));
		if (dest->size() >= 80)
			break;
	}
	while (!dest->empty() && dest->back() == ' ')
		dest->pop_back();
	if (dest->empty())
		*dest = "camera";
}

bool
video_name(const char* name)
{
	if (strncmp(name, "video", 5) != 0)
		return false;
	if (name[5] < '0' || name[5] > '9')
		return false;
	for (const char* p = name + 5; *p != '\0'; p++) {
		if (*p < '0' || *p > '9')
			return false;
	}
	return true;
}

struct JpegErr {
	jpeg_error_mgr pub;
	jmp_buf jump;
};

void
jpeg_fail(j_common_ptr cinfo)
{
	JpegErr* err = reinterpret_cast<JpegErr*>(cinfo->err);
	longjmp(err->jump, 1);
}

// UVC MJPEG often has a few padding bytes. libjpeg still decodes the
// picture and its default warning printer would write a line per frame.
void
jpeg_quiet(j_common_ptr)
{
}

bool
mjpeg_to_i420(const uint8_t* jpeg, size_t len, uint8_t* dest, uint32_t width,
	uint32_t height, uint32_t stride)
{
	if (jpeg == nullptr || len < 4 || dest == nullptr)
		return false;
	jpeg_decompress_struct cinfo;
	JpegErr err;
	memset(&cinfo, 0, sizeof(cinfo));
	cinfo.err = jpeg_std_error(&err.pub);
	err.pub.error_exit = jpeg_fail;
	err.pub.output_message = jpeg_quiet;
	if (setjmp(err.jump)) {
		jpeg_destroy_decompress(&cinfo);
		return false;
	}
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, const_cast<unsigned char*>(jpeg),
		static_cast<unsigned long>(len));
	if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
		jpeg_destroy_decompress(&cinfo);
		return false;
	}
	if (cinfo.image_width != width || cinfo.image_height != height
		|| cinfo.num_components < 3) {
		static int logged = 0;
		if (logged == 0) {
			logged = 1;
			fprintf(stderr, "kanso-camera: jpeg is %ux%u, stream is %ux%u\n",
				static_cast<unsigned>(cinfo.image_width),
				static_cast<unsigned>(cinfo.image_height), width, height);
		}
		jpeg_destroy_decompress(&cinfo);
		return false;
	}
	cinfo.out_color_space = JCS_YCbCr;
	jpeg_start_decompress(&cinfo);
	if (cinfo.output_components != 3 || cinfo.output_width != width) {
		jpeg_destroy_decompress(&cinfo);
		return false;
	}
	int rowBytes = static_cast<int>(cinfo.output_width)
		* cinfo.output_components;
	JSAMPARRAY rows = (*cinfo.mem->alloc_sarray)(
		reinterpret_cast<j_common_ptr>(&cinfo), JPOOL_IMAGE,
		static_cast<JDIMENSION>(rowBytes), 1);
	uint8_t* yPlane = dest;
	uint8_t* uPlane = dest + static_cast<size_t>(stride) * height;
	uint8_t* vPlane = uPlane
		+ static_cast<size_t>(stride / 2) * (height / 2);
	while (cinfo.output_scanline < cinfo.output_height) {
		unsigned line = cinfo.output_scanline;
		if (jpeg_read_scanlines(&cinfo, rows, 1) != 1)
			break;
		JSAMPLE* p = rows[0];
		for (uint32_t x = 0; x < width; x++)
			yPlane[static_cast<size_t>(line) * stride + x] = p[x * 3];
		if ((line & 1u) == 0) {
			uint8_t* u = uPlane + static_cast<size_t>(line / 2) * (stride / 2);
			uint8_t* v = vPlane + static_cast<size_t>(line / 2) * (stride / 2);
			for (uint32_t x = 0; x < width / 2; x++) {
				u[x] = p[(x * 2) * 3 + 1];
				v[x] = p[(x * 2) * 3 + 2];
			}
		}
	}
	bool full = cinfo.output_scanline >= height;
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	return full;
}

bool
yuyv_to_i420(const uint8_t* src, size_t len, uint32_t bytesPerLine,
	uint8_t* dest, uint32_t width, uint32_t height, uint32_t stride)
{
	if (bytesPerLine < width * 2)
		return false;
	if (len < static_cast<size_t>(bytesPerLine) * height)
		return false;
	uint8_t* yPlane = dest;
	uint8_t* uPlane = dest + static_cast<size_t>(stride) * height;
	uint8_t* vPlane = uPlane
		+ static_cast<size_t>(stride / 2) * (height / 2);
	for (uint32_t y = 0; y < height; y++) {
		const uint8_t* row = src + static_cast<size_t>(y) * bytesPerLine;
		for (uint32_t x = 0; x < width; x += 2) {
			yPlane[static_cast<size_t>(y) * stride + x] = row[x * 2];
			yPlane[static_cast<size_t>(y) * stride + x + 1] = row[x * 2 + 2];
			if ((y & 1u) == 0) {
				uint32_t cx = x / 2;
				uPlane[static_cast<size_t>(y / 2) * (stride / 2) + cx] = row[x * 2 + 1];
				vPlane[static_cast<size_t>(y / 2) * (stride / 2) + cx] = row[x * 2 + 3];
			}
		}
	}
	return true;
}

void
add_mode(std::vector<CameraMode>* modes, uint32_t fourcc, uint32_t width,
	uint32_t height, uint32_t fps)
{
	if (width < 2 || height < 2 || (width & 1u) || (height & 1u))
		return;
	if (width > 4096 || height > 2160)
		return;
	if (fps == 0)
		fps = 30;
	// One fps per size keeps MJPEG on cameras that advertise dozens of
	// YUYV intervals. 80 covers both formats on a C910-class device.
	if (modes->size() >= 80)
		return;
	for (const CameraMode& mode : *modes) {
		if (mode.fourcc == fourcc && mode.width == width
			&& mode.height == height && mode.fps == fps)
			return;
	}
	CameraMode mode;
	mode.fourcc = fourcc;
	mode.width = width;
	mode.height = height;
	mode.fps = fps;
	modes->push_back(mode);
}

void
add_intervals(int fd, uint32_t fourcc, uint32_t width, uint32_t height,
	std::vector<CameraMode>* modes)
{
	v4l2_frmivalenum interval;
	memset(&interval, 0, sizeof(interval));
	interval.pixel_format = fourcc;
	interval.width = width;
	interval.height = height;
	uint32_t best = 0;
	uint32_t bestDist = 1000;
	bool any = false;
	for (interval.index = 0;
		xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) == 0;
		interval.index++) {
		any = true;
		uint32_t fps = 0;
		if (interval.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
			fps = fps_from(interval.discrete.numerator,
				interval.discrete.denominator);
		} else {
			uint32_t fast = fps_from(interval.stepwise.min.numerator,
				interval.stepwise.min.denominator);
			uint32_t slow = fps_from(interval.stepwise.max.numerator,
				interval.stepwise.max.denominator);
			fps = 30;
			if (fast != 0 && 30 > fast)
				fps = fast;
			if (slow != 0 && 30 < slow)
				fps = slow;
		}
		if (fps == 0)
			continue;
		uint32_t dist = fps > 30 ? fps - 30 : 30 - fps;
		if (best == 0 || dist < bestDist) {
			best = fps;
			bestDist = dist;
		}
		if (interval.type != V4L2_FRMIVAL_TYPE_DISCRETE)
			break;
	}
	if (!any || best == 0)
		best = 30;
	add_mode(modes, fourcc, width, height, best);
}

bool
size_on_step(const v4l2_frmsize_stepwise& step, uint32_t width, uint32_t height)
{
	if (width < step.min_width || width > step.max_width)
		return false;
	if (height < step.min_height || height > step.max_height)
		return false;
	uint32_t sw = step.step_width == 0 ? 1 : step.step_width;
	uint32_t sh = step.step_height == 0 ? 1 : step.step_height;
	return ((width - step.min_width) % sw) == 0
		&& ((height - step.min_height) % sh) == 0;
}

void
enumerate_modes(int fd, std::vector<CameraMode>* modes)
{
	uint32_t formats[8];
	int formatCount = 0;
	v4l2_fmtdesc fmt;
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	for (fmt.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &fmt) == 0; fmt.index++) {
		uint32_t fourcc = fmt.pixelformat;
		if (fourcc != V4L2_PIX_FMT_MJPEG && fourcc != V4L2_PIX_FMT_YUYV)
			continue;
		if (formatCount < 8)
			formats[formatCount++] = fourcc;
	}
	for (int i = 0; i < formatCount; i++) {
		if (formats[i] == V4L2_PIX_FMT_MJPEG && i != 0) {
			uint32_t swap = formats[0];
			formats[0] = formats[i];
			formats[i] = swap;
		}
	}
	for (int fi = 0; fi < formatCount; fi++) {
		uint32_t fourcc = formats[fi];
		v4l2_frmsizeenum size;
		memset(&size, 0, sizeof(size));
		size.pixel_format = fourcc;
		for (size.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) == 0;
			size.index++) {
			if (size.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
				add_intervals(fd, fourcc, size.discrete.width,
					size.discrete.height, modes);
				continue;
			}
			const v4l2_frmsize_stepwise& step = size.stepwise;
			const uint32_t wanted[][2] = {
				{1280, 720}, {640, 480}, {320, 240}, {1920, 1080},
				{step.min_width, step.min_height},
				{step.max_width, step.max_height},
			};
			for (size_t n = 0; n < sizeof(wanted) / sizeof(wanted[0]); n++) {
				if (size_on_step(step, wanted[n][0], wanted[n][1]))
					add_intervals(fd, fourcc, wanted[n][0], wanted[n][1], modes);
			}
			break;
		}
	}
}

const CameraDevice*
find_previous(const std::vector<CameraDevice>& previous, const std::string& node)
{
	for (const CameraDevice& device : previous) {
		if (device.node == node)
			return &device;
	}
	return nullptr;
}

struct FeedState {
	int fd = -1;
	CameraMode mode;
	uint32_t bytesPerLine = 0;
	void* mem[4] = {};
	size_t memLen[4] = {};
	unsigned bufCount = 0;
	pthread_t thread = 0;
	bool started = false;
	std::atomic<bool> stop{false};
	std::atomic<bool> failed{false};
	std::mutex mu;
	std::vector<Ring*> rings;
	bool loggedBad = false;
};

uint64_t
buffer_time(const v4l2_buffer& buf)
{
	if ((buf.flags & V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC) != 0) {
		return static_cast<uint64_t>(buf.timestamp.tv_sec) * 1000000000ull
			+ static_cast<uint64_t>(buf.timestamp.tv_usec) * 1000ull;
	}
	timespec ts;
	memset(&ts, 0, sizeof(ts));
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull
		+ static_cast<uint64_t>(ts.tv_nsec);
}

void*
feed_thread(void* arg)
{
	FeedState* feed = static_cast<FeedState*>(arg);
	uint32_t stride = feed->mode.width;
	size_t slot = static_cast<size_t>(stride) * feed->mode.height
		+ static_cast<size_t>(stride / 2) * (feed->mode.height / 2) * 2;
	std::vector<uint8_t> frame(slot);
	while (!feed->stop.load(std::memory_order_acquire)) {
		pollfd pfd;
		pfd.fd = feed->fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int pr = poll(&pfd, 1, 200);
		if (pr < 0 && errno == EINTR)
			continue;
		if (pr < 0) {
			feed->failed.store(true);
			break;
		}
		if (pr == 0)
			continue;
		v4l2_buffer buf;
		memset(&buf, 0, sizeof(buf));
		buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		buf.memory = V4L2_MEMORY_MMAP;
		if (xioctl(feed->fd, VIDIOC_DQBUF, &buf) != 0) {
			if (errno == EAGAIN)
				continue;
			feed->failed.store(true);
			break;
		}
		bool ok = false;
		if (buf.index < feed->bufCount && feed->mem[buf.index] != nullptr) {
			const uint8_t* src = static_cast<const uint8_t*>(feed->mem[buf.index]);
			size_t used = buf.bytesused;
			if (feed->mode.fourcc == V4L2_PIX_FMT_MJPEG)
				ok = mjpeg_to_i420(src, used, frame.data(), feed->mode.width,
					feed->mode.height, stride);
			else
				ok = yuyv_to_i420(src, used, feed->bytesPerLine, frame.data(),
					feed->mode.width, feed->mode.height, stride);
		}
		if (ok) {
			uint64_t ns = buffer_time(buf);
			std::lock_guard<std::mutex> lock(feed->mu);
			for (Ring* ring : feed->rings)
				ring_publish(ring, frame.data(), frame.size(), ns);
		} else if (!feed->loggedBad) {
			feed->loggedBad = true;
			fprintf(stderr, "kanso-camera: frame decode failed\n");
		}
		if (xioctl(feed->fd, VIDIOC_QBUF, &buf) != 0) {
			feed->failed.store(true);
			break;
		}
	}
	return nullptr;
}

void
feed_release_buffers(FeedState* feed)
{
	for (unsigned i = 0; i < feed->bufCount && i < 4; i++) {
		if (feed->mem[i] != nullptr && feed->mem[i] != MAP_FAILED)
			munmap(feed->mem[i], feed->memLen[i]);
		feed->mem[i] = nullptr;
	}
	if (feed->fd >= 0) {
		v4l2_requestbuffers req;
		memset(&req, 0, sizeof(req));
		req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		req.memory = V4L2_MEMORY_MMAP;
		req.count = 0;
		xioctl(feed->fd, VIDIOC_REQBUFS, &req);
		close(feed->fd);
		feed->fd = -1;
	}
}

}  // namespace

Ring::Ring(Ring&& other) noexcept
	: memfd(other.memfd),
	  eventfd(other.eventfd),
	  header(other.header),
	  base(other.base),
	  map_bytes(other.map_bytes),
	  slot_bytes(other.slot_bytes)
{
	other.memfd = -1;
	other.eventfd = -1;
	other.header = nullptr;
	other.base = nullptr;
	other.map_bytes = 0;
	other.slot_bytes = 0;
}

Ring&
Ring::operator=(Ring&& other) noexcept
{
	if (this == &other)
		return *this;
	ring_close(this);
	memfd = other.memfd;
	eventfd = other.eventfd;
	header = other.header;
	base = other.base;
	map_bytes = other.map_bytes;
	slot_bytes = other.slot_bytes;
	other.memfd = -1;
	other.eventfd = -1;
	other.header = nullptr;
	other.base = nullptr;
	other.map_bytes = 0;
	other.slot_bytes = 0;
	return *this;
}

Ring::~Ring()
{
	ring_close(this);
}

const char*
fourcc_name(uint32_t fourcc)
{
	if (fourcc == V4L2_PIX_FMT_MJPEG)
		return "MJPEG";
	if (fourcc == V4L2_PIX_FMT_YUYV)
		return "YUYV";
	return "OTHER";
}

bool
scan_devices(const std::vector<CameraDevice>& previous,
	std::vector<CameraDevice>* out)
{
	out->clear();
	DIR* dir = opendir("/dev");
	if (dir == nullptr)
		return false;
	while (dirent* ent = readdir(dir)) {
		if (!video_name(ent->d_name))
			continue;
		std::string node = std::string("/dev/") + ent->d_name;
		int fd = open(node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			if (errno == EBUSY) {
				const CameraDevice* kept = find_previous(previous, node);
				if (kept != nullptr)
					out->push_back(*kept);
			}
			continue;
		}
		v4l2_capability cap;
		memset(&cap, 0, sizeof(cap));
		if (xioctl(fd, VIDIOC_QUERYCAP, &cap) != 0) {
			close(fd);
			continue;
		}
		unsigned caps = cap.capabilities;
		if ((cap.capabilities & V4L2_CAP_DEVICE_CAPS) != 0)
			caps = cap.device_caps;
		if ((caps & V4L2_CAP_VIDEO_CAPTURE) == 0) {
			close(fd);
			continue;
		}
		CameraDevice device;
		device.node = node;
		char id[80];
		copy_token(reinterpret_cast<const char*>(cap.bus_info),
			sizeof(cap.bus_info), id, sizeof(id));
		if (id[0] == '\0') {
			size_t nameLen = strlen(ent->d_name);
			if (nameLen >= sizeof(id))
				nameLen = sizeof(id) - 1;
			memcpy(id, ent->d_name, nameLen);
			id[nameLen] = '\0';
		}
		device.id = id;
		copy_name(reinterpret_cast<const char*>(cap.card), sizeof(cap.card),
			&device.name);
		uint32_t vendor = 0;
		uint32_t product = 0;
		std::string serial;
		if (usb_identity(node, &vendor, &product, &serial)) {
			device.serial = serial;
			std::string known = usb_device_name(vendor, product);
			if (!known.empty())
				device.name = known;
		}
		enumerate_modes(fd, &device.modes);
		close(fd);
		if (device.modes.empty())
			continue;
		out->push_back(std::move(device));
	}
	closedir(dir);
	std::vector<std::string> ids;
	std::vector<std::string> names;
	ids.reserve(out->size());
	names.reserve(out->size());
	for (const CameraDevice& device : *out) {
		ids.push_back(device.id);
		names.push_back(device.name);
	}
	for (size_t i = 0; i < out->size(); i++) {
		int copies = 0;
		for (const std::string& id : ids) {
			if (id == ids[i])
				copies++;
		}
		if (copies > 1)
			out->at(i).id = ids[i] + "-" + out->at(i).node.substr(5);
		int sameName = 0;
		for (const std::string& name : names) {
			if (name == names[i])
				sameName++;
		}
		if (sameName > 1 && !out->at(i).serial.empty()) {
			std::string suffix = " " + out->at(i).serial;
			const std::string& current = out->at(i).name;
			if (current.size() < suffix.size()
				|| current.compare(current.size() - suffix.size(),
					suffix.size(), suffix) != 0)
				out->at(i).name += suffix;
		}
	}
	std::sort(out->begin(), out->end(),
		[](const CameraDevice& a, const CameraDevice& b) {
			return a.id < b.id;
		});
	return true;
}

const CameraMode*
choose_mode(const CameraDevice& device, uint32_t width, uint32_t height,
	uint32_t fps)
{
	uint32_t wantW = width == 0 ? 1280 : width;
	uint32_t wantH = height == 0 ? 720 : height;
	uint32_t wantF = fps == 0 ? 30 : fps;
	const CameraMode* best = nullptr;
	int64_t bestScore = 0x7fffffffffffffffLL;
	for (const CameraMode& mode : device.modes) {
		int64_t score = 0;
		if (mode.fourcc != V4L2_PIX_FMT_MJPEG)
			score += 1000000;
		int64_t dw = static_cast<int64_t>(mode.width) - wantW;
		int64_t dh = static_cast<int64_t>(mode.height) - wantH;
		int64_t df = static_cast<int64_t>(mode.fps) - wantF;
		if (dw < 0)
			dw = -dw;
		if (dh < 0)
			dh = -dh;
		if (df < 0)
			df = -df;
		score += dw * 1000 + dh * 1000 + df;
		if (score < bestScore) {
			bestScore = score;
			best = &mode;
		}
	}
	return best;
}

void
ring_close(Ring* ring)
{
	if (ring == nullptr)
		return;
	if (ring->base != nullptr && ring->map_bytes != 0)
		munmap(ring->base, ring->map_bytes);
	if (ring->memfd >= 0)
		close(ring->memfd);
	if (ring->eventfd >= 0)
		close(ring->eventfd);
	ring->base = nullptr;
	ring->header = nullptr;
	ring->memfd = -1;
	ring->eventfd = -1;
	ring->map_bytes = 0;
	ring->slot_bytes = 0;
}

bool
ring_create(Ring* ring, const CameraMode& mode, const char** why)
{
	ring_close(ring);
	*why = "bad size";
	if (mode.width < 2 || mode.height < 2 || (mode.width & 1u)
		|| (mode.height & 1u) || mode.width > 4096 || mode.height > 2160)
		return false;
	uint64_t yBytes = static_cast<uint64_t>(mode.width) * mode.height;
	uint64_t cBytes = static_cast<uint64_t>(mode.width / 2) * (mode.height / 2);
	uint64_t slot = yBytes + cBytes + cBytes;
	if (slot == 0 || slot > 16ull * 1024ull * 1024ull) {
		*why = "frame too large";
		return false;
	}
	size_t bytes = sizeof(CameraRingHeader) + static_cast<size_t>(slot) * kRingSlots;
	int memfd = memfd_create("kanso-camera", MFD_CLOEXEC);
	if (memfd < 0) {
		*why = "memfd";
		return false;
	}
	if (ftruncate(memfd, static_cast<off_t>(bytes)) != 0) {
		close(memfd);
		*why = "memfd";
		return false;
	}
	void* map = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
	if (map == MAP_FAILED) {
		close(memfd);
		*why = "mmap";
		return false;
	}
	int ev = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (ev < 0) {
		munmap(map, bytes);
		close(memfd);
		*why = "eventfd";
		return false;
	}
	CameraRingHeader* header = static_cast<CameraRingHeader*>(map);
	memset(header, 0, sizeof(*header));
	header->magic = kRingMagic;
	header->width = mode.width;
	header->height = mode.height;
	header->stride = mode.width;
	header->format = kRingFormatI420;
	header->slot_count = kRingSlots;
	header->slot_bytes = static_cast<uint32_t>(slot);
	ring->memfd = memfd;
	ring->eventfd = ev;
	ring->header = header;
	ring->base = static_cast<uint8_t*>(map);
	ring->map_bytes = bytes;
	ring->slot_bytes = static_cast<uint32_t>(slot);
	return true;
}

void
ring_publish(Ring* ring, const uint8_t* i420, size_t bytes, uint64_t monoNs)
{
	if (ring == nullptr || ring->header == nullptr || ring->base == nullptr)
		return;
	if (bytes != ring->slot_bytes || ring->header->slot_count == 0)
		return;
	uint32_t index = __atomic_load_n(&ring->header->write_index, __ATOMIC_RELAXED);
	uint32_t slot = index % ring->header->slot_count;
	uint8_t* dest = ring->base + sizeof(CameraRingHeader)
		+ static_cast<size_t>(slot) * ring->slot_bytes;
	memcpy(dest, i420, bytes);
	ring->header->mono_ns[slot] = monoNs;
	__atomic_store_n(&ring->header->write_index, index + 1, __ATOMIC_RELEASE);
	uint64_t one = 1;
	ssize_t n = write(ring->eventfd, &one, sizeof(one));
	if (n < 0 && errno != EAGAIN) {
		// The client still sees the release store. A full eventfd means
		// it has not read yet, which is the slow-client case.
	}
}

Feed*
feed_start(const std::string& node, const CameraMode& want, const char** why)
{
	*why = "open failed";
	int fd = open(node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		*why = "device busy";
		return nullptr;
	}
	v4l2_format fmt;
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	fmt.fmt.pix.width = want.width;
	fmt.fmt.pix.height = want.height;
	fmt.fmt.pix.pixelformat = want.fourcc;
	fmt.fmt.pix.field = V4L2_FIELD_NONE;
	if (xioctl(fd, VIDIOC_S_FMT, &fmt) != 0 || fmt.fmt.pix.pixelformat != want.fourcc) {
		close(fd);
		*why = "format refused";
		return nullptr;
	}
	uint32_t width = fmt.fmt.pix.width;
	uint32_t height = fmt.fmt.pix.height;
	if (width < 2 || height < 2 || (width & 1u) || (height & 1u)
		|| width > 4096 || height > 2160) {
		close(fd);
		*why = "bad size";
		return nullptr;
	}
	v4l2_streamparm parm;
	memset(&parm, 0, sizeof(parm));
	parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	parm.parm.capture.timeperframe.numerator = 1;
	parm.parm.capture.timeperframe.denominator = want.fps == 0 ? 30 : want.fps;
	xioctl(fd, VIDIOC_S_PARM, &parm);
	v4l2_requestbuffers req;
	memset(&req, 0, sizeof(req));
	req.count = 4;
	req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	req.memory = V4L2_MEMORY_MMAP;
	if (xioctl(fd, VIDIOC_REQBUFS, &req) != 0 || req.count < 2) {
		close(fd);
		*why = "no buffers";
		return nullptr;
	}
	FeedState* feed = new FeedState();
	feed->fd = fd;
	feed->mode.fourcc = want.fourcc;
	feed->mode.width = width;
	feed->mode.height = height;
	feed->mode.fps = want.fps == 0 ? 30 : want.fps;
	feed->bytesPerLine = fmt.fmt.pix.bytesperline;
	if (feed->bytesPerLine == 0 && want.fourcc == V4L2_PIX_FMT_YUYV)
		feed->bytesPerLine = width * 2;
	unsigned count = req.count;
	if (count > 4)
		count = 4;
	for (unsigned i = 0; i < count; i++) {
		v4l2_buffer buf;
		memset(&buf, 0, sizeof(buf));
		buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		buf.memory = V4L2_MEMORY_MMAP;
		buf.index = i;
		if (xioctl(fd, VIDIOC_QUERYBUF, &buf) != 0) {
			feed_release_buffers(feed);
			delete feed;
			*why = "no buffers";
			return nullptr;
		}
		void* mem = mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED,
			fd, buf.m.offset);
		if (mem == MAP_FAILED) {
			feed_release_buffers(feed);
			delete feed;
			*why = "mmap";
			return nullptr;
		}
		feed->mem[i] = mem;
		feed->memLen[i] = buf.length;
		if (xioctl(fd, VIDIOC_QBUF, &buf) != 0) {
			feed_release_buffers(feed);
			delete feed;
			*why = "queue";
			return nullptr;
		}
		feed->bufCount = i + 1;
	}
	int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	if (xioctl(fd, VIDIOC_STREAMON, &type) != 0) {
		feed_release_buffers(feed);
		delete feed;
		*why = "stream on";
		return nullptr;
	}
	if (pthread_create(&feed->thread, nullptr, feed_thread, feed) != 0) {
		xioctl(fd, VIDIOC_STREAMOFF, &type);
		feed_release_buffers(feed);
		delete feed;
		*why = "thread";
		return nullptr;
	}
	feed->started = true;
	return reinterpret_cast<Feed*>(feed);
}

void*
fixture_thread(void* arg)
{
	FeedState* feed = static_cast<FeedState*>(arg);
	uint32_t width = feed->mode.width;
	uint32_t height = feed->mode.height;
	size_t yBytes = static_cast<size_t>(width) * height;
	size_t cBytes = static_cast<size_t>(width / 2) * (height / 2);
	std::vector<uint8_t> frame(yBytes + cBytes + cBytes, 0);
	memset(frame.data() + yBytes, 128, cBytes + cBytes);
	while (!feed->stop.load(std::memory_order_acquire)) {
		timespec ts;
		memset(&ts, 0, sizeof(ts));
		clock_gettime(CLOCK_MONOTONIC, &ts);
		uint64_t ns = static_cast<uint64_t>(ts.tv_sec) * 1000000000ull
			+ static_cast<uint64_t>(ts.tv_nsec);
		{
			std::lock_guard<std::mutex> lock(feed->mu);
			for (Ring* ring : feed->rings)
				ring_publish(ring, frame.data(), frame.size(), ns);
		}
		timespec pause;
		pause.tv_sec = 0;
		pause.tv_nsec = 50000000;
		nanosleep(&pause, nullptr);
	}
	return nullptr;
}

Feed*
feed_fixture(const CameraMode& mode)
{
	if (mode.width < 2 || mode.height < 2)
		return nullptr;
	FeedState* feed = new FeedState();
	feed->fd = -1;
	feed->mode = mode;
	if (feed->mode.fps == 0)
		feed->mode.fps = 30;
	if (pthread_create(&feed->thread, nullptr, fixture_thread, feed) != 0) {
		delete feed;
		return nullptr;
	}
	feed->started = true;
	return reinterpret_cast<Feed*>(feed);
}

const CameraMode*
feed_mode(const Feed* feed)
{
	if (feed == nullptr)
		return nullptr;
	return &reinterpret_cast<const FeedState*>(feed)->mode;
}

void
feed_add_ring(Feed* feed, Ring* ring)
{
	if (feed == nullptr || ring == nullptr)
		return;
	FeedState* state = reinterpret_cast<FeedState*>(feed);
	std::lock_guard<std::mutex> lock(state->mu);
	state->rings.push_back(ring);
}

void
feed_remove_ring(Feed* feed, Ring* ring)
{
	if (feed == nullptr)
		return;
	FeedState* state = reinterpret_cast<FeedState*>(feed);
	std::lock_guard<std::mutex> lock(state->mu);
	state->rings.erase(
		std::remove(state->rings.begin(), state->rings.end(), ring),
		state->rings.end());
}

int
feed_ring_count(Feed* feed)
{
	if (feed == nullptr)
		return 0;
	FeedState* state = reinterpret_cast<FeedState*>(feed);
	std::lock_guard<std::mutex> lock(state->mu);
	return static_cast<int>(state->rings.size());
}

bool
feed_failed(const Feed* feed)
{
	if (feed == nullptr)
		return true;
	return reinterpret_cast<const FeedState*>(feed)->failed.load();
}

void
feed_stop(Feed* feed)
{
	if (feed == nullptr)
		return;
	FeedState* state = reinterpret_cast<FeedState*>(feed);
	state->stop.store(true, std::memory_order_release);
	if (state->fd >= 0) {
		int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		xioctl(state->fd, VIDIOC_STREAMOFF, &type);
	}
	if (state->started)
		pthread_join(state->thread, nullptr);
	feed_release_buffers(state);
	delete state;
}

}  // namespace camera
}  // namespace kanso
