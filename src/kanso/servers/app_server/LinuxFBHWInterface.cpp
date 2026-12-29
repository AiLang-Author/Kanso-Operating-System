#include "LinuxFBHWInterface.h"

#include "KansoDesktopStream.h"
#include "RenderingBuffer.h"

#include "../../libs/hw/FramebufferPick.h"
#include "../../libs/hw/PixelConvert.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>


static void
CopyField(char* dst, size_t n, const char* src)
{
	if (n == 0)
		return;
	if (src == NULL)
		src = "";
	strncpy(dst, src, n - 1);
	dst[n - 1] = '\0';
}


static int64_t
MonotonicNs()
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}


class LinuxFBHWInterface::ExternalBuffer : public RenderingBuffer {
public:
	ExternalBuffer()
		:
		fBits(NULL),
		fWidth(0),
		fHeight(0),
		fBytesPerRow(0),
		fSpace(B_NO_COLOR_SPACE)
	{
	}

	void Set(void* bits, int32 width, int32 height, int32 bytesPerRow,
		color_space space)
	{
		fBits = bits;
		fWidth = width;
		fHeight = height;
		fBytesPerRow = bytesPerRow;
		fSpace = space;
	}

	virtual status_t InitCheck() const
	{
		return fBits != NULL && fWidth > 0 && fHeight > 0 ? B_OK : B_NO_INIT;
	}

	virtual color_space ColorSpace() const { return fSpace; }
	virtual void* Bits() const { return fBits; }
	virtual uint32 BytesPerRow() const { return (uint32)fBytesPerRow; }
	virtual uint32 Width() const { return (uint32)fWidth; }
	virtual uint32 Height() const { return (uint32)fHeight; }

private:
	void* fBits;
	int32 fWidth;
	int32 fHeight;
	int32 fBytesPerRow;
	color_space fSpace;
};


static bool
ModeSizeMatches(const display_mode& mode, int width, int height, color_space space)
{
	return mode.timing.h_display == width
		&& mode.timing.v_display == height
		&& mode.virtual_width == width
		&& mode.virtual_height == height
		&& mode.space == (uint32)space;
}


LinuxFBHWInterface::LinuxFBHWInterface()
	:
	fBorrowed(NULL),
	fFront(NULL),
	fBack(NULL),
	fInitStatus(B_NO_INIT),
	fFbScore(0),
	fLastPickNs(0)
{
	memset(&fMode, 0, sizeof(fMode));
	fFbPath[0] = '\0';
	fFbName[0] = '\0';
}


LinuxFBHWInterface::LinuxFBHWInterface(kanso::FBDevice* borrowed)
	:
	fBorrowed(borrowed),
	fFront(NULL),
	fBack(NULL),
	fInitStatus(B_NO_INIT),
	fFbScore(0),
	fLastPickNs(0)
{
	memset(&fMode, 0, sizeof(fMode));
	fFbPath[0] = '\0';
	fFbName[0] = '\0';
}


LinuxFBHWInterface::~LinuxFBHWInterface()
{
	Shutdown();
}


kanso::FBDevice&
LinuxFBHWInterface::Device()
{
	return fBorrowed != NULL ? *fBorrowed : fDevice;
}


const kanso::FBDevice&
LinuxFBHWInterface::Device() const
{
	return fBorrowed != NULL ? *fBorrowed : fDevice;
}


color_space
LinuxFBHWInterface::FrontSpace() const
{
	const kanso::NativePixelFormat& fmt = Device().Format();
	// HWInterface::_CopyToFront (software cursor) only converts B_RGB32,
	// B_RGB24, and B_RGB16. Flush itself uses PixelConvert for any 32/24/16
	// channel layout. Other layouts still flush correctly; the cursor blit
	// does not.
	if (kanso::IsBgr32(fmt))
		return B_RGB32;
	if (fmt.bitsPerPixel == 24 && fmt.blue.offset == 0 && fmt.blue.length == 8
		&& fmt.green.offset == 8 && fmt.green.length == 8
		&& fmt.red.offset == 16 && fmt.red.length == 8) {
		return B_RGB24;
	}
	if (fmt.bitsPerPixel == 16 && fmt.blue.offset == 0 && fmt.blue.length == 5
		&& fmt.green.offset == 5 && fmt.green.length == 6
		&& fmt.red.offset == 11 && fmt.red.length == 5) {
		return B_RGB16;
	}
	return B_RGB32;
}


void
LinuxFBHWInterface::FillMode()
{
	memset(&fMode, 0, sizeof(fMode));
	int width = Device().Width();
	int height = Device().Height();
	fMode.timing.h_display = (uint16)width;
	fMode.timing.h_sync_start = (uint16)width;
	fMode.timing.h_sync_end = (uint16)width;
	fMode.timing.h_total = (uint16)width;
	fMode.timing.v_display = (uint16)height;
	fMode.timing.v_sync_start = (uint16)height;
	fMode.timing.v_sync_end = (uint16)height;
	fMode.timing.v_total = (uint16)height;
	fMode.space = FrontSpace();
	fMode.virtual_width = (uint16)width;
	fMode.virtual_height = (uint16)height;
}


void
LinuxFBHWInterface::AdoptBuffers()
{
	if (fFront == NULL)
		fFront = new(std::nothrow) ExternalBuffer;
	if (fBack == NULL)
		fBack = new(std::nothrow) ExternalBuffer;
	if (fFront == NULL || fBack == NULL)
		return;

	kanso::FBDevice& device = Device();
	fBack->Set(device.BackBuffer(), device.Width(), device.Height(),
		device.BackBufferStride(), B_RGB32);
	fFront->Set(device.Front(), device.Width(), device.Height(),
		device.LineLength(), FrontSpace());
	FillMode();
}


status_t
LinuxFBHWInterface::Initialize()
{
	if (fInitStatus == B_OK)
		return B_OK;

	kanso::FBDevice& device = Device();
	if (!device.HasFrame()) {
		if (fBorrowed != NULL)
			return B_NO_INIT;
		const char* sysfs = getenv("KANSO_FB_SYSFS");
		if (sysfs == NULL || sysfs[0] == '\0')
			sysfs = "/sys/class/graphics";
		kanso::FramebufferChoice choice;
		const char* path = "/dev/fb0";
		bool picked = kanso::PickFramebuffer(sysfs, &choice) == 0;
		if (picked)
			path = choice.path;
		int rc = fDevice.Open(path);
		if (rc != 0)
			return rc;
		rc = fConsole.Activate();
		if (rc != 0) {
			fDevice.Close();
			return rc;
		}
		if (picked) {
			CopyField(fFbPath, sizeof(fFbPath), choice.path);
			CopyField(fFbName, sizeof(fFbName), choice.name);
			fFbScore = choice.score;
		} else {
			CopyField(fFbPath, sizeof(fFbPath), path);
			fFbName[0] = '\0';
			fFbScore = kanso::FramebufferScore("");
		}
		fLastPickNs = MonotonicNs();
	}

	AdoptBuffers();
	if (fFront == NULL || fBack == NULL || fFront->InitCheck() != B_OK
		|| fBack->InitCheck() != B_OK) {
		Shutdown();
		return B_NO_MEMORY;
	}
	fInitStatus = B_OK;
	// Initialize already sets fMode to the device mode, so Screen::SetMode
	// sees no change and never calls our SetMode. DrawingEngines attach
	// their Painter only on this notification; without it they draw
	// through a null buffer.
	_NotifyFrameBufferChanged();
	return B_OK;
}


status_t
LinuxFBHWInterface::Shutdown()
{
	// Text mode before the mapping is dropped. Member destruction does the
	// same if Shutdown was not called.
	fConsole.Restore();
	if (fBorrowed == NULL)
		fDevice.Close();
	delete fFront;
	delete fBack;
	fFront = NULL;
	fBack = NULL;
	fInitStatus = B_NO_INIT;
	memset(&fMode, 0, sizeof(fMode));
	return B_OK;
}


EventStream*
LinuxFBHWInterface::CreateEventStream()
{
	if (fInitStatus != B_OK)
		return NULL;
	return new(std::nothrow) KansoDesktopStream(Device().Width(),
		Device().Height());
}


status_t
LinuxFBHWInterface::SetMode(const display_mode& mode)
{
	if (fInitStatus != B_OK)
		return fInitStatus;
	if (ModeSizeMatches(mode, Device().Width(), Device().Height(),
			FrontSpace())) {
		// Callers expect attached engines to be (re)notified on success.
		_NotifyFrameBufferChanged();
		return B_OK;
	}
	// FBDevice::Open already raised a 640x480 fallback through
	// FramebufferPreferredMode (EDID detailed timing, else 1024x768)
	// before this mode was adopted. A later size change is not reliable.
	// KMS owns real mode switches (GFX-012).
	return B_NOT_SUPPORTED;
}


void
LinuxFBHWInterface::GetMode(display_mode* mode)
{
	if (mode == NULL)
		return;
	*mode = fMode;
}


status_t
LinuxFBHWInterface::GetDeviceInfo(accelerant_device_info* info)
{
	if (info == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;
	memset(info, 0, sizeof(*info));
	info->version = 1;
	strlcpy(info->name, "Kanso Linux fbdev", sizeof(info->name));
	strlcpy(info->chipset, "kanso LinuxFB", sizeof(info->chipset));
	info->memory = (uint32)Device().MapLength();
	return B_OK;
}


status_t
LinuxFBHWInterface::GetModeList(display_mode** _modeList, uint32* _count)
{
	if (_modeList == NULL || _count == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;
	display_mode* list = new(std::nothrow) display_mode[1];
	if (list == NULL)
		return B_NO_MEMORY;
	list[0] = fMode;
	*_modeList = list;
	*_count = 1;
	return B_OK;
}


status_t
LinuxFBHWInterface::GetPixelClockLimits(display_mode* mode, uint32* _low,
	uint32* _high)
{
	(void)mode;
	(void)_low;
	(void)_high;
	return B_NOT_SUPPORTED;
}


status_t
LinuxFBHWInterface::GetTimingConstraints(display_timing_constraints* constraints)
{
	(void)constraints;
	return B_NOT_SUPPORTED;
}


status_t
LinuxFBHWInterface::ProposeMode(display_mode* candidate, const display_mode* low,
	const display_mode* high)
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
LinuxFBHWInterface::GetPreferredMode(display_mode* mode)
{
	if (mode == NULL)
		return B_BAD_VALUE;
	if (fInitStatus != B_OK)
		return fInitStatus;
	*mode = fMode;
	return B_OK;
}


sem_id
LinuxFBHWInterface::RetraceSemaphore()
{
	// No semaphore is released on vblank. Callers use WaitForRetrace.
	return B_NOT_SUPPORTED;
}


status_t
LinuxFBHWInterface::WaitForRetrace(bigtime_t timeout)
{
	(void)timeout;
	// FBIO_WAITFORVSYNC blocks for one vblank and has no timeout argument.
	if (fInitStatus != B_OK)
		return fInitStatus;
	int rc = Device().WaitVSync();
	if (rc == 0)
		return B_OK;
	if (rc == -ENOTTY || rc == -EOPNOTSUPP || rc == -EINVAL || rc == -ENODEV
		|| rc == -ENOSYS) {
		return B_NOT_SUPPORTED;
	}
	return rc;
}


status_t
LinuxFBHWInterface::SetDPMSMode(uint32 state)
{
	(void)state;
	return B_NOT_SUPPORTED;
}


uint32
LinuxFBHWInterface::DPMSMode()
{
	return 0;
}


uint32
LinuxFBHWInterface::DPMSCapabilities()
{
	return 0;
}


status_t
LinuxFBHWInterface::SetBrightness(float brightness)
{
	(void)brightness;
	return B_NOT_SUPPORTED;
}


status_t
LinuxFBHWInterface::GetBrightness(float* brightness)
{
	(void)brightness;
	return B_NOT_SUPPORTED;
}


int
LinuxFBHWInterface::DupFramebufferFd() const
{
	const kanso::FBDevice& dev = Device();
	if (!dev.IsOpen())
		return -1;
	return ::fcntl(dev.Fd(), F_DUPFD_CLOEXEC, 0);
}


RenderingBuffer*
LinuxFBHWInterface::FrontBuffer() const
{
	return fFront;
}


RenderingBuffer*
LinuxFBHWInterface::BackBuffer() const
{
	return fBack;
}


bool
LinuxFBHWInterface::IsDoubleBuffered() const
{
	return true;
}


void
LinuxFBHWInterface::_CopyBackToFront(BRegion& region)
{
	if (fInitStatus != B_OK)
		return;

	if (fBorrowed == NULL)
		MaybeRetarget();
	if (!Device().HasFrame())
		return;

	int32 count = region.CountRects();
	if (count <= 0)
		return;

	kanso::Rect stack[32];
	kanso::Rect* rects = stack;
	kanso::Rect* heap = NULL;
	if (count > 32) {
		heap = new(std::nothrow) kanso::Rect[count];
		if (heap == NULL)
			return;
		rects = heap;
	}
	for (int32 i = 0; i < count; i++) {
		clipping_rect clip = region.RectAtInt(i);
		rects[i].left = clip.left;
		rects[i].top = clip.top;
		rects[i].right = clip.right + 1;
		rects[i].bottom = clip.bottom + 1;
	}
	Device().Flush(rects, (int)count);
	delete[] heap;
}


void
LinuxFBHWInterface::MaybeRetarget()
{
	// ConsoleGuard stays in graphics mode across the switch. Restoring
	// the VT here would flash the console and drop the desktop.
	if (fBorrowed != NULL)
		return;

	int64_t now = MonotonicNs();
	if (fLastPickNs != 0 && now - fLastPickNs < 500000000LL)
		return;
	fLastPickNs = now;

	const char* sysfs = getenv("KANSO_FB_SYSFS");
	if (sysfs == NULL || sysfs[0] == '\0')
		sysfs = "/sys/class/graphics";

	kanso::FramebufferChoice next;
	int picked = kanso::PickFramebuffer(sysfs, &next);
	bool nodeExists = fFbPath[0] != '\0' && access(fFbPath, F_OK) == 0;
	bool should = false;
	if (!fDevice.IsOpen())
		should = picked == 0;
	else if (picked == 0)
		should = kanso::FramebufferShouldSwitch(fFbPath, fFbName, fFbScore,
			&next, nodeExists);
	if (!should)
		return;

	char oldPath[64];
	CopyField(oldPath, sizeof(oldPath), fFbPath);
	if (fDevice.Open(next.path) != 0) {
		if (oldPath[0] != '\0')
			fDevice.Open(oldPath);
		return;
	}
	CopyField(fFbPath, sizeof(fFbPath), next.path);
	CopyField(fFbName, sizeof(fFbName), next.name);
	fFbScore = next.score;
	AdoptBuffers();
	_NotifyFrameBufferChanged();
}
