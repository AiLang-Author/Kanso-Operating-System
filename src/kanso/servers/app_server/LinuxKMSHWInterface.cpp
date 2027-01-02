#include "LinuxKMSHWInterface.h"

#include "KansoDesktopStream.h"
#include "LinuxKMSOutput.h"
#include "RenderingBuffer.h"

#include "../../libs/hw/DRMPick.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <OS.h>


namespace {

const uint32 kDrmPhsync = 1u << 0;
const uint32 kDrmPvsync = 1u << 2;
const uint32 kDrmInterlace = 1u << 4;

const char* DRMSysfs()
{
	const char* path = getenv("KANSO_DRM_SYSFS");
	return path != NULL && path[0] != '\0' ? path : "/sys/class/drm";
}

}  // namespace


void
LinuxKMSHWInterface::FillTiming(display_mode* mode,
	const kanso::DRMDisplayMode& src)
{
	memset(mode, 0, sizeof(*mode));
	mode->timing.pixel_clock = src.clock_khz;
	mode->timing.h_display = src.h_display;
	mode->timing.h_sync_start = src.h_sync_start;
	mode->timing.h_sync_end = src.h_sync_end;
	mode->timing.h_total = src.h_total;
	mode->timing.v_display = src.v_display;
	mode->timing.v_sync_start = src.v_sync_start;
	mode->timing.v_sync_end = src.v_sync_end;
	mode->timing.v_total = src.v_total;
	uint32 flags = 0;
	if (src.flags & kDrmPhsync)
		flags |= B_POSITIVE_HSYNC;
	if (src.flags & kDrmPvsync)
		flags |= B_POSITIVE_VSYNC;
	if (src.flags & kDrmInterlace)
		flags |= B_TIMING_INTERLACED;
	mode->timing.flags = flags;
	mode->space = B_RGB32;
	mode->virtual_width = src.h_display;
	mode->virtual_height = src.v_display;
}


class LinuxKMSHWInterface::ExternalBuffer : public RenderingBuffer {
public:
	ExternalBuffer()
		:
		fBits(NULL),
		fWidth(0),
		fHeight(0),
		fBytesPerRow(0)
	{
	}

	void Set(void* bits, int32 width, int32 height, int32 bytesPerRow)
	{
		fBits = bits;
		fWidth = width;
		fHeight = height;
		fBytesPerRow = bytesPerRow;
	}

	virtual status_t InitCheck() const
	{
		return fBits != NULL && fWidth > 0 && fHeight > 0 ? B_OK : B_NO_INIT;
	}

	virtual color_space ColorSpace() const { return B_RGB32; }
	virtual void* Bits() const { return fBits; }
	virtual uint32 BytesPerRow() const { return (uint32)fBytesPerRow; }
	virtual uint32 Width() const { return (uint32)fWidth; }
	virtual uint32 Height() const { return (uint32)fHeight; }

private:
	void* fBits;
	int32 fWidth;
	int32 fHeight;
	int32 fBytesPerRow;
};


LinuxKMSHWInterface::LinuxKMSHWInterface()
	:
	fPrimary(NULL),
	fCardNumber(-1),
	fFront(NULL),
	fBack(NULL),
	fBackBits(NULL),
	fBackWidth(0),
	fBackHeight(0),
	fBackStride(0),
	fInitStatus(B_NO_INIT),
	fFlipThread(-1),
	fWakeRead(-1),
	fWakeWrite(-1),
	fFlipQuit(false),
	fSwitchRead(-1),
	fReleased(false)
{
	memset(&fMode, 0, sizeof(fMode));
	memset(fCards, 0, sizeof(fCards));
	memset(fOutputs, 0, sizeof(fOutputs));
	pthread_mutex_init(&fPresentLock, NULL);
}


LinuxKMSHWInterface::LinuxKMSHWInterface(LinuxKMSHWInterface* primary,
	int card)
	:
	LinuxKMSHWInterface()
{
	fPrimary = primary;
	fCardNumber = card;
}


LinuxKMSHWInterface::~LinuxKMSHWInterface()
{
	if (fPrimary != NULL) {
		for (int i = 0; i < kMaxOthers; i++) {
			if (fPrimary->fCards[i] == this)
				fPrimary->fCards[i] = NULL;
		}
	}
	Shutdown();
	pthread_mutex_destroy(&fPresentLock);
}


status_t
LinuxKMSHWInterface::Fail(int rc, const char* step)
{
	fprintf(stderr, "kms: %s: %s\n", step, strerror(rc < 0 ? -rc : rc));
	Shutdown();
	return rc < 0 ? rc : B_ERROR;
}


bool
LinuxKMSHWInterface::AllocateBack()
{
	int width = fDevice.Width();
	int height = fDevice.Height();
	int stride = fDevice.Stride();
	if (width <= 0 || height <= 0 || stride < width * 4)
		return false;
	if (fViewScale != 1) {
		width = (int)roundf(width * fViewScale);
		height = (int)roundf(height * fViewScale);
		stride = width * 4;
	}
	size_t bytes = (size_t)stride * (size_t)height;
	void* bits = calloc(1, bytes);
	if (bits == NULL)
		return false;
	free(fBackBits);
	fBackBits = bits;
	fBackWidth = width;
	fBackHeight = height;
	fBackStride = stride;
	return true;
}


void
LinuxKMSHWInterface::CreateOtherScreens(BObjectList<HWInterface>& list)
{
	if (fInitStatus != B_OK)
		return;
	// The first time nothing is lit yet.
	pthread_mutex_lock(&fPresentLock);
	int count = fDevice.LightNew(0);
	pthread_mutex_unlock(&fPresentLock);
	for (int i = 0; i < count && i < kMaxOthers; i++) {
		if (fOutputs[i] != NULL)
			continue;
		LinuxKMSOutput* output
			= new(std::nothrow) LinuxKMSOutput(this, &fDevice, i);
		if (output == NULL || !list.AddItem(output)) {
			delete output;
			continue;
		}
		fOutputs[i] = output;
	}
	if (fPrimary != NULL)
		return;

	for (int card = 0; card < 32; card++) {
		int next = kMaxOthers;
		bool known = card == fCardNumber;
		for (int i = kMaxOthers - 1; i >= 0; i--) {
			if (fCards[i] == NULL)
				next = i;
			else
				known |= fCards[i]->fCardNumber == card;
		}
		if (known || next == kMaxOthers
			|| !kanso::DRMCardConnected(DRMSysfs(), card))
			continue;
		LinuxKMSHWInterface* other
			= new(std::nothrow) LinuxKMSHWInterface(this, card);
		if (other == NULL || !list.AddItem(other)) {
			delete other;
			continue;
		}
		fCards[next] = other;
	}
}


void
LinuxKMSHWInterface::ForgetOutput(LinuxKMSOutput* output)
{
	for (int i = 0; i < kMaxOthers; i++) {
		if (fOutputs[i] == output)
			fOutputs[i] = NULL;
	}
}


void
LinuxKMSHWInterface::FillMode(const kanso::DRMDisplayMode& mode)
{
	FillTiming(&fMode, mode);
}


void
LinuxKMSHWInterface::PointFront()
{
	if (fFront == NULL)
		return;
	fFront->Set(fDevice.Target(), fDevice.Width(), fDevice.Height(),
		fDevice.Stride());
}


void
LinuxKMSHWInterface::AdoptBuffers()
{
	if (fFront == NULL)
		fFront = new(std::nothrow) ExternalBuffer;
	if (fBack == NULL)
		fBack = new(std::nothrow) ExternalBuffer;
	if (fFront == NULL || fBack == NULL)
		return;

	fBack->Set(fBackBits, fBackWidth, fBackHeight, fBackStride);
	PointFront();
	kanso::DRMDisplayMode mode;
	if (fDevice.CurrentMode(&mode))
		FillMode(mode);
}


status_t
LinuxKMSHWInterface::Initialize()
{
	if (fInitStatus == B_OK)
		return B_OK;

	char path[64];
	int rc = 0;
	if (fPrimary != NULL) {
		snprintf(path, sizeof(path), "/dev/dri/card%d", fCardNumber);
	} else {
		const char* fbDevice = getenv("KANSO_FB_DEVICE");
		if (fbDevice == NULL || fbDevice[0] == '\0')
			fbDevice = "/sys/class/graphics/fb0/device";
		kanso::DRMCardChoice choice;
		rc = kanso::PickDRMCard(DRMSysfs(), fbDevice, &choice);
		if (rc != 0)
			return Fail(rc, "pick");
		strlcpy(path, choice.path, sizeof(path));
		fCardNumber = choice.index;
	}

	rc = fDevice.Open(path);
	if (rc != 0) {
		fprintf(stderr, "kms: open %s: %s\n", path, strerror(-rc));
		Shutdown();
		return rc;
	}

	if (fPrimary == NULL) {
		rc = fConsole.Activate();
		if (rc != 0)
			return Fail(rc, "console");
	}

	rc = fDevice.SetMaster();
	if (rc != 0)
		return Fail(rc, "master");

	rc = fDevice.Modeset();
	if (rc != 0)
		return Fail(rc, "modeset");

	if (!AllocateBack()) {
		Shutdown();
		return B_NO_MEMORY;
	}
	AdoptBuffers();
	if (fFront == NULL || fBack == NULL || fFront->InitCheck() != B_OK
		|| fBack->InitCheck() != B_OK || fDevice.Target() == NULL) {
		Shutdown();
		return B_NO_MEMORY;
	}

	fInitStatus = B_OK;
	fPrev.MakeEmpty();
	fPending.MakeEmpty();
	// The lock screen runs on another VT. Hand the screen over when the
	// kernel asks instead of drawing over it.
	if (fPrimary == NULL) {
		int switchFd = fConsole.TakeSwitching();
		if (switchFd >= 0)
			fSwitchRead = switchFd;
		else
			fprintf(stderr, "kms: vt switching: %s\n", strerror(-switchFd));
	}
	// A flip can complete after the last CopyBackToFront of a burst. The
	// watch thread publishes fPending when that event arrives.
	status_t watch = StartFlipThread();
	if (watch != B_OK)
		fprintf(stderr, "kms: flip watch: %s\n", strerror(watch));
	fprintf(stderr, "%s %dx%d kms\n", fDevice.Driver(), fDevice.Width(),
		fDevice.Height());
	// Drawing engines attach their painter on this notification.
	_NotifyFrameBufferChanged();
	return B_OK;
}


status_t
LinuxKMSHWInterface::Shutdown()
{
	// Stop the watch before closing the fd it polls. Then wait out a
	// CopyBackToFront that still holds fPresentLock, so the buffers it
	// copies are not freed under it.
	StopFlipThread();
	pthread_mutex_lock(&fPresentLock);
	// Drop the card first. Last close hands the CRTC back to the fbdev
	// helper, and only then is the VT returned to text.
	for (int i = 0; i < kMaxOthers; i++) {
		if (fOutputs[i] != NULL)
			fOutputs[i]->Detach();
		if (fCards[i] != NULL)
			fCards[i]->fPrimary = NULL;
		fOutputs[i] = NULL;
		fCards[i] = NULL;
	}
	fDevice.Close();
	if (fPrimary == NULL)
		fConsole.Restore();
	fSwitchRead = -1;
	fReleased = false;
	delete fFront;
	delete fBack;
	fFront = NULL;
	fBack = NULL;
	free(fBackBits);
	fBackBits = NULL;
	fPrev.MakeEmpty();
	fPending.MakeEmpty();
	fInitStatus = B_NO_INIT;
	memset(&fMode, 0, sizeof(fMode));
	pthread_mutex_unlock(&fPresentLock);
	return B_OK;
}


EventStream*
LinuxKMSHWInterface::CreateEventStream()
{
	if (fInitStatus != B_OK)
		return NULL;
	return new(std::nothrow) KansoDesktopStream(fDevice.Width(),
		fDevice.Height());
}


status_t
LinuxKMSHWInterface::SetMode(const display_mode& mode)
{
	if (fInitStatus != B_OK)
		return fInitStatus;
	// Modeset reallocates the buffers the flip thread writes. Hold the
	// same lock that thread takes so the two cannot overlap.
	const bool took = !IsWriteLocked();
	if (took && !LockExclusiveAccess())
		return B_ERROR;

	status_t status = B_OK;
	if (mode.timing.h_display == fMode.timing.h_display
		&& mode.timing.v_display == fMode.timing.v_display
		&& mode.timing.pixel_clock == fMode.timing.pixel_clock
		&& mode.space == B_RGB32) {
		_NotifyFrameBufferChanged();
	} else {
		display_mode previous = fMode;
		int rc = fDevice.SetMode(mode.timing.h_display, mode.timing.v_display,
			mode.timing.pixel_clock);
		if (rc != 0) {
			status = rc;
		} else if (!AllocateBack()) {
			if (fDevice.SetMode(previous.timing.h_display,
					previous.timing.v_display,
					previous.timing.pixel_clock) == 0) {
				AdoptBuffers();
				_NotifyFrameBufferChanged();
			}
			status = B_NO_MEMORY;
		} else {
			fPrev.MakeEmpty();
			fPending.MakeEmpty();
			AdoptBuffers();
			if (fFront == NULL || fBack == NULL || fFront->InitCheck() != B_OK
				|| fBack->InitCheck() != B_OK) {
				status = B_NO_MEMORY;
			} else {
				_NotifyFrameBufferChanged();
			}
		}
	}

	if (took)
		UnlockExclusiveAccess();
	return status;
}


void
LinuxKMSHWInterface::GetMode(display_mode* mode)
{
	if (mode == NULL)
		return;
	*mode = fMode;
}


bool
LinuxKMSHWInterface::GetMonitorName(BString& id, BString& label)
{
	char idText[64];
	char labelText[64];
	if (!fDevice.OutputName(-1, idText, sizeof(idText), labelText,
			sizeof(labelText)))
		return false;
	id = idText;
	label = labelText;
	return true;
}


bool
LinuxKMSHWInterface::GetPhysicalSize(float& width, float& height)
{
	int w;
	int h;
	if (!fDevice.OutputSize(-1, &w, &h))
		return false;
	width = w;
	height = h;
	return true;
}


status_t
LinuxKMSHWInterface::SetViewScale(float scale)
{
	if (fInitStatus != B_OK)
		return fInitStatus;
	pthread_mutex_lock(&fPresentLock);
	float previous = fViewScale;
	fViewScale = scale;
	bool allocated = AllocateBack();
	if (allocated) {
		fPrev.MakeEmpty();
		fPending.MakeEmpty();
		AdoptBuffers();
	} else
		fViewScale = previous;
	pthread_mutex_unlock(&fPresentLock);
	if (!allocated)
		return B_NO_MEMORY;
	_NotifyFrameBufferChanged();
	return B_OK;
}


bool
LinuxKMSHWInterface::IsMonitorConnected()
{
	return fInitStatus == B_OK && fDevice.OutputConnected(-1);
}


status_t
LinuxKMSHWInterface::MonitorPluggedIn()
{
	if (fInitStatus != B_OK)
		return fInitStatus;

	// It may be another monitor than before.
	fDevice.RefreshModes();
	kanso::DRMDisplayMode mode;
	bool known = false;
	for (int i = 0; i < fDevice.ModeCount(); i++) {
		known |= fDevice.ModeAt(i, &mode)
			&& mode.h_display == fMode.timing.h_display
			&& mode.v_display == fMode.timing.v_display
			&& mode.clock_khz == fMode.timing.pixel_clock;
	}
	display_mode preferred;
	if (!known && GetPreferredMode(&preferred) == B_OK)
		return SetMode(preferred);

	pthread_mutex_lock(&fPresentLock);
	int rc = fDevice.Reclaim();
	pthread_mutex_unlock(&fPresentLock);
	return rc;
}


bool
LinuxKMSHWInterface::CanChangeMonitors()
{
	pthread_mutex_lock(&fPresentLock);
	bool can = fInitStatus == B_OK && !fReleased;
	pthread_mutex_unlock(&fPresentLock);
	return can;
}


status_t
LinuxKMSHWInterface::RelightOutput(int index)
{
	pthread_mutex_lock(&fPresentLock);
	int rc = fReleased ? -EPERM : fDevice.RelightOther(index, 0);
	pthread_mutex_unlock(&fPresentLock);
	return rc;
}


status_t
LinuxKMSHWInterface::GetDeviceInfo(accelerant_device_info* info)
{
	if (info == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;
	memset(info, 0, sizeof(*info));
	info->version = 1;
	strlcpy(info->name, "Kanso KMS", sizeof(info->name));
	strlcpy(info->chipset, fDevice.Driver(), sizeof(info->chipset));
	uint64 bytes = (uint64)fDevice.Stride() * (uint64)fDevice.Height() * 2ull;
	if (bytes > 0xffffffffull)
		bytes = 0xffffffffull;
	info->memory = (uint32)bytes;
	return B_OK;
}


status_t
LinuxKMSHWInterface::GetModeList(display_mode** _modeList, uint32* _count)
{
	if (_modeList == NULL || _count == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;

	int count = fDevice.ModeCount();
	if (count <= 0) {
		display_mode* list = new(std::nothrow) display_mode[1];
		if (list == NULL)
			return B_NO_MEMORY;
		list[0] = fMode;
		*_modeList = list;
		*_count = 1;
		return B_OK;
	}

	display_mode* list = new(std::nothrow) display_mode[count];
	if (list == NULL)
		return B_NO_MEMORY;
	for (int i = 0; i < count; i++) {
		kanso::DRMDisplayMode mode;
		if (!fDevice.ModeAt(i, &mode)) {
			delete[] list;
			return B_ERROR;
		}
		FillTiming(&list[i], mode);
	}
	*_modeList = list;
	*_count = (uint32)count;
	return B_OK;
}


status_t
LinuxKMSHWInterface::GetPixelClockLimits(display_mode* mode, uint32* _low,
	uint32* _high)
{
	(void)mode;
	(void)_low;
	(void)_high;
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSHWInterface::GetTimingConstraints(
	display_timing_constraints* constraints)
{
	(void)constraints;
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSHWInterface::ProposeMode(display_mode* candidate,
	const display_mode* low, const display_mode* high)
{
	if (candidate == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;
	if (low != NULL && high != NULL) {
		uint16 h = fMode.timing.h_display;
		uint16 v = fMode.timing.v_display;
		if (h < low->timing.h_display || h > high->timing.h_display
			|| v < low->timing.v_display || v > high->timing.v_display) {
			return B_NOT_SUPPORTED;
		}
	}
	*candidate = fMode;
	return B_OK;
}


status_t
LinuxKMSHWInterface::GetPreferredMode(display_mode* mode)
{
	if (mode == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;
	for (int i = 0; i < fDevice.ModeCount(); i++) {
		kanso::DRMDisplayMode picked;
		if (!fDevice.ModeAt(i, &picked))
			continue;
		if (!picked.preferred)
			continue;
		FillTiming(mode, picked);
		return B_OK;
	}
	*mode = fMode;
	return B_OK;
}


sem_id
LinuxKMSHWInterface::RetraceSemaphore()
{
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSHWInterface::WaitForRetrace(bigtime_t timeout)
{
	(void)timeout;
	if (fInitStatus != B_OK)
		return fInitStatus;
	int rc = fDevice.WaitVBlank();
	if (rc == 0)
		return B_OK;
	if (rc == -ENOTTY || rc == -EOPNOTSUPP || rc == -EINVAL || rc == -ENODEV
		|| rc == -ENOSYS) {
		return B_NOT_SUPPORTED;
	}
	return rc;
}


status_t
LinuxKMSHWInterface::SetDPMSMode(uint32 state)
{
	if (fInitStatus != B_OK)
		return fInitStatus;
	for (int i = 0; i < kMaxOthers; i++) {
		if (fCards[i] != NULL)
			fCards[i]->SetDPMSMode(state);
	}
	int rc = fDevice.SetDPMS(state);
	if (rc == 0)
		return B_OK;
	if (rc == -ENOTSUP || rc == -EOPNOTSUPP || rc == -EINVAL || rc == -ENOSYS)
		return B_NOT_SUPPORTED;
	return rc;
}


uint32
LinuxKMSHWInterface::DPMSMode()
{
	return fDevice.DPMS();
}


uint32
LinuxKMSHWInterface::DPMSCapabilities()
{
	return fDevice.DPMSCaps();
}


status_t
LinuxKMSHWInterface::SetBrightness(float brightness)
{
	(void)brightness;
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSHWInterface::GetBrightness(float* brightness)
{
	(void)brightness;
	return B_NOT_SUPPORTED;
}


int
LinuxKMSHWInterface::DupFramebufferFd() const
{
	if (fInitStatus != B_OK)
		return -1;
	return fDevice.ExportDisplayedFd();
}


int32
LinuxKMSHWInterface::FramebufferStride() const
{
	if (fInitStatus != B_OK)
		return 0;
	return (int32)fDevice.DisplayedStride();
}


int32
LinuxKMSHWInterface::FramebufferMapLength() const
{
	if (fInitStatus != B_OK)
		return 0;
	uint64_t size = fDevice.DisplayedSize();
	if (size > 0x7fffffff)
		return 0;
	return (int32)size;
}


RenderingBuffer*
LinuxKMSHWInterface::FrontBuffer() const
{
	return fFront;
}


RenderingBuffer*
LinuxKMSHWInterface::BackBuffer() const
{
	return fBack;
}


bool
LinuxKMSHWInterface::IsDoubleBuffered() const
{
	return true;
}


status_t
LinuxKMSHWInterface::Present(const BRegion& neu)
{
	BRegion pass(neu);
	// The buffer that is not scanning out missed the previous frame.
	if (fDevice.PageFlipSupported() && fPrev.CountRects() > 0)
		pass.Include(&fPrev);

	PointFront();
	if (fFront == NULL || fFront->InitCheck() != B_OK)
		return B_NO_INIT;

	BRect box = pass.Frame();
	status_t status = HWInterface::CopyBackToFront(box);
	if (status != B_OK)
		return status;

	box = _FrontFrame(box & (BRect)fBack->Bounds());
	int rc = fDevice.Publish((int)box.left, (int)box.top, (int)box.right,
		(int)box.bottom);
	if (rc == -EBUSY) {
		// Not queued. Leave fPrev alone: this damage was not shown.
		fPending = neu;
		return B_OK;
	}
	if (rc != 0) {
		fPending = neu;
		return rc;
	}

	// Remember only this frame's new damage. The next hidden buffer is
	// the one now showing, which lacks that damage and nothing older.
	if (fDevice.PageFlipSupported())
		fPrev = neu;
	else
		fPrev.MakeEmpty();
	fPending.MakeEmpty();
	return B_OK;
}


void
LinuxKMSHWInterface::RepaintAfterResume()
{
	if (fReleased || fDevice.ScanningImported())
		return;
	if (fBack == NULL || fBack->InitCheck() != B_OK)
		return;

	for (int i = 0; i < kMaxOthers; i++) {
		if (fOutputs[i] != NULL)
			fOutputs[i]->Repaint();
	}

	BRegion all;
	all.Include((BRect)fBack->Bounds());
	fPrev.MakeEmpty();
	fPending.MakeEmpty();
	if (Present(all) != B_OK)
		return;
	// The buffer that just went to the back still has the wiped frame.
	if (fDevice.PageFlipSupported())
		Present(all);
}


status_t
LinuxKMSHWInterface::CopyBackToFront(const BRect& frame)
{
	if (fInitStatus != B_OK)
		return fInitStatus;
	if (!frame.IsValid())
		return B_BAD_VALUE;

	// Drawing threads hold the parallel lock, not the exclusive lock, so
	// more than one can be here. fPrev and fPending live on the heap.
	pthread_mutex_lock(&fPresentLock);

	// The watch thread also drains. Whichever runs first under this lock
	// takes the event. Do not block the drawing thread on vblank.
	fDevice.DrainFlip(0);
	// An imported framebuffer owns the CRTC. Keep the damage and present
	// it after HideScanout flips the dumb buffer back. -EBUSY is the wrong
	// signal here: the flip thread would retry Present and spin.
	if (fReleased || fDevice.ScanningImported() || fDevice.FlipPending()) {
		fPending.Include(frame);
		pthread_mutex_unlock(&fPresentLock);
		return B_OK;
	}

	BRegion neu(frame);
	if (fPending.CountRects() > 0)
		neu.Include(&fPending);
	status_t status = Present(neu);
	pthread_mutex_unlock(&fPresentLock);
	return status;
}


status_t
LinuxKMSHWInterface::StartFlipThread()
{
	int pipefd[2];
	if (pipe(pipefd) != 0)
		return -errno;
	fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
	fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
	fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
	fWakeRead = pipefd[0];
	fWakeWrite = pipefd[1];
	fFlipQuit.store(false);

	fFlipThread = spawn_thread(FlipThreadEntry, "kms flip",
		B_DISPLAY_PRIORITY, this);
	if (fFlipThread < B_OK) {
		status_t error = fFlipThread;
		fFlipThread = -1;
		StopFlipThread();
		return error;
	}
	if (resume_thread(fFlipThread) != B_OK) {
		kill_thread(fFlipThread);
		status_t result = B_OK;
		wait_for_thread(fFlipThread, &result);
		fFlipThread = -1;
		StopFlipThread();
		return B_BAD_THREAD_ID;
	}
	return B_OK;
}


void
LinuxKMSHWInterface::StopFlipThread()
{
	fFlipQuit.store(true);
	if (fWakeWrite >= 0) {
		char byte = 1;
		ssize_t wrote = write(fWakeWrite, &byte, 1);
		(void)wrote;
	}
	if (fFlipThread >= B_OK) {
		status_t result = B_OK;
		wait_for_thread(fFlipThread, &result);
		fFlipThread = -1;
	}
	if (fWakeRead >= 0) {
		close(fWakeRead);
		fWakeRead = -1;
	}
	if (fWakeWrite >= 0) {
		close(fWakeWrite);
		fWakeWrite = -1;
	}
}


int32
LinuxKMSHWInterface::FlipThreadEntry(void* data)
{
	return static_cast<LinuxKMSHWInterface*>(data)->FlipLoop();
}


namespace {

int64_t
ClockMs(clockid_t id)
{
	struct timespec ts;
	if (clock_gettime(id, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

}  // namespace


int32
LinuxKMSHWInterface::FlipLoop()
{
	// CLOCK_MONOTONIC stops across suspend. CLOCK_BOOTTIME does not.
	// A gap larger than the poll wait means the machine just woke.
	int64_t lastMono = ClockMs(CLOCK_MONOTONIC);
	int64_t lastBoot = ClockMs(CLOCK_BOOTTIME);

	while (!fFlipQuit.load()) {
		struct pollfd pfd[3];
		int nfds = 0;
		int drmSlot = -1;
		if (fDevice.Fd() >= 0) {
			drmSlot = nfds;
			pfd[nfds].fd = fDevice.Fd();
			pfd[nfds].events = POLLIN;
			pfd[nfds].revents = 0;
			nfds++;
		}
		pfd[nfds].fd = fWakeRead;
		pfd[nfds].events = POLLIN;
		pfd[nfds].revents = 0;
		int wakeSlot = nfds;
		nfds++;
		int switchSlot = -1;
		if (fSwitchRead >= 0) {
			switchSlot = nfds;
			pfd[nfds].fd = fSwitchRead;
			pfd[nfds].events = POLLIN;
			pfd[nfds].revents = 0;
			nfds++;
		}

		int rc = poll(pfd, nfds, 500);
		if (fFlipQuit.load())
			break;
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		int64_t mono = ClockMs(CLOCK_MONOTONIC);
		int64_t boot = ClockMs(CLOCK_BOOTTIME);
		int64_t monoDelta = mono - lastMono;
		int64_t bootDelta = boot - lastBoot;
		lastMono = mono;
		lastBoot = boot;
		bool resumed = bootDelta > monoDelta + 1000;

		if (rc == 0 && !resumed)
			continue;
		if (switchSlot >= 0 && (pfd[switchSlot].revents & POLLIN) != 0)
			HandleSwitch();
		if (pfd[wakeSlot].revents & POLLIN) {
			char buf[32];
			while (read(fWakeRead, buf, sizeof(buf)) > 0) {
			}
		}
		if (drmSlot >= 0
			&& (pfd[drmSlot].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0
			&& (pfd[drmSlot].revents & POLLIN) == 0)
			break;
		bool drmEvent = drmSlot >= 0 && (pfd[drmSlot].revents & POLLIN) != 0;
		if (!drmEvent && !resumed)
			continue;
		if (!LockExclusiveAccess())
			continue;
		// Exclusive lock, then fPresentLock. A drawing thread holds the
		// parallel lock and may hold fPresentLock. Taking them in this
		// order cannot deadlock with that thread.
		pthread_mutex_lock(&fPresentLock);
		if (fInitStatus == B_OK && !fFlipQuit.load()) {
			fDevice.DrainFlip(0);
			if (resumed)
				RepaintAfterResume();
			else if (!fReleased && !fDevice.ScanningImported()
				&& !fDevice.FlipPending() && fPending.CountRects() > 0) {
				BRegion neu(fPending);
				Present(neu);
			}
		}
		pthread_mutex_unlock(&fPresentLock);
		UnlockExclusiveAccess();
	}
	return 0;
}


void
LinuxKMSHWInterface::HandleSwitch()
{
	// Only the last request counts: a release and an acquire that both
	// queued while the thread was busy leave the VT where it ended up.
	char buf[16];
	char last = 0;
	ssize_t got;
	while ((got = read(fSwitchRead, buf, sizeof(buf))) > 0)
		last = buf[got - 1];
	if (last == 'r')
		ReleaseDisplay();
	else if (last == 'a')
		ReclaimDisplay();
}


void
LinuxKMSHWInterface::ReleaseCard()
{
	if (!LockExclusiveAccess())
		return;
	pthread_mutex_lock(&fPresentLock);
	fReleased = true;
	for (int i = 0; i < kMaxOthers; i++) {
		if (fOutputs[i] != NULL)
			fOutputs[i]->SetReleased(true);
	}
	int rc = fDevice.DropMaster();
	if (rc != 0)
		fprintf(stderr, "kms: card%d: drop master: %s\n", fCardNumber,
			strerror(-rc));
	pthread_mutex_unlock(&fPresentLock);
	UnlockExclusiveAccess();
}


void
LinuxKMSHWInterface::ReclaimCard()
{
	if (!LockExclusiveAccess())
		return;
	pthread_mutex_lock(&fPresentLock);
	int rc = fDevice.SetMaster();
	if (rc == 0)
		rc = fDevice.Reclaim();
	if (rc != 0)
		fprintf(stderr, "kms: card%d: reclaim: %s\n", fCardNumber,
			strerror(-rc));
	fReleased = false;
	for (int i = 0; i < kMaxOthers; i++) {
		if (fOutputs[i] != NULL)
			fOutputs[i]->SetReleased(false);
	}
	RepaintAfterResume();
	pthread_mutex_unlock(&fPresentLock);
	UnlockExclusiveAccess();
}


void
LinuxKMSHWInterface::ReleaseDisplay()
{
	ReleaseCard();
	for (int i = 0; i < kMaxOthers; i++) {
		if (fCards[i] != NULL)
			fCards[i]->ReleaseCard();
	}
	// Refusing would leave the switch pending and the lock screen behind
	// the desktop, so always let it go.
	int rc = fConsole.AllowRelease();
	if (rc != 0)
		fprintf(stderr, "kms: vt release: %s\n", strerror(-rc));
}


void
LinuxKMSHWInterface::ReclaimDisplay()
{
	ReclaimCard();
	for (int i = 0; i < kMaxOthers; i++) {
		if (fCards[i] != NULL)
			fCards[i]->ReclaimCard();
	}
	int rc = fConsole.AckAcquire();
	if (rc != 0)
		fprintf(stderr, "kms: vt acquire: %s\n", strerror(-rc));
	// Nobody looked while the other console had the screen.
	_NotifyMonitorsChanged();
}


status_t
LinuxKMSHWInterface::ImportScanout(int dmabuf, uint32_t width, uint32_t height,
	uint32_t stride, uint32_t format, uint32_t* fb)
{
	// The flip thread takes the exclusive HW lock, then this mutex.
	// Do not take the HW lock here.
	pthread_mutex_lock(&fPresentLock);
	int rc = fDevice.ImportScanout(dmabuf, width, height, stride, format, fb);
	pthread_mutex_unlock(&fPresentLock);
	return rc;
}


status_t
LinuxKMSHWInterface::ShowScanout(uint32_t fb)
{
	pthread_mutex_lock(&fPresentLock);
	int rc = fDevice.ShowScanout(fb);
	pthread_mutex_unlock(&fPresentLock);
	return rc;
}


status_t
LinuxKMSHWInterface::HideScanout()
{
	pthread_mutex_lock(&fPresentLock);
	int rc = fDevice.HideScanout();
	pthread_mutex_unlock(&fPresentLock);
	return rc;
}


status_t
LinuxKMSHWInterface::ReleaseScanout(uint32_t fb)
{
	pthread_mutex_lock(&fPresentLock);
	int rc = fDevice.ReleaseScanout(fb);
	pthread_mutex_unlock(&fPresentLock);
	return rc;
}
