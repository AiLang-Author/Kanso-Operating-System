/*
 * Per-window offscreen buffer and its HWInterface wrapper.
 * Based on the RenkuOS compositor by Ian Dumych (MIT).
 * Adapted for Kanso OS: mmap instead of create_area, no shadows or
 * edge blending.
 */

#include "WindowBuffer.h"

#include <string.h>
#include <syslog.h>
#include <sys/mman.h>

#include <Accelerant.h>
#include <OS.h>
#include <Region.h>

#include "Compositor.h"


static const int32 kCapacityStep = 128;
static const uint64 kMaxBufferSize = 512 * 1024 * 1024;


static inline int32
round_up_capacity(int32 size)
{
	return (size + kCapacityStep - 1) / kCapacityStep * kCapacityStep;
}


static inline size_t
page_align(size_t size)
{
	size_t ps = 4096;
	return (size + ps - 1) & ~(ps - 1);
}


WindowBuffer::WindowBuffer()
	:
	fPixels(NULL),
	fMappedSize(0),
	fCapacityWidth(0),
	fCapacityHeight(0),
	fLeft(0),
	fTop(0),
	fWidth(0),
	fHeight(0)
{
}


WindowBuffer::~WindowBuffer()
{
	_Free();
}


status_t
WindowBuffer::InitCheck() const
{
	return fPixels != NULL ? B_OK : B_NO_INIT;
}


color_space
WindowBuffer::ColorSpace() const
{
	return B_RGBA32;
}


void*
WindowBuffer::Bits() const
{
	return fPixels - (intptr_t)fTop * BytesPerRow() - (intptr_t)fLeft * 4;
}


uint32
WindowBuffer::BytesPerRow() const
{
	return fCapacityWidth * 4;
}


uint32
WindowBuffer::Width() const
{
	if (fPixels == NULL)
		return 0;
	return max_c(fLeft + fWidth, 1);
}


uint32
WindowBuffer::Height() const
{
	if (fPixels == NULL)
		return 0;
	return max_c(fTop + fHeight, 1);
}


bool
WindowBuffer::SetFrame(const BRect& frame)
{
	if (!frame.IsValid())
		return false;

	int32 left = (int32)frame.left;
	int32 top = (int32)frame.top;
	int32 width = frame.IntegerWidth() + 1;
	int32 height = frame.IntegerHeight() + 1;

	if (left == fLeft && top == fTop && width == fWidth && height == fHeight
		&& fPixels != NULL) {
		return false;
	}

	if (width > fCapacityWidth || height > fCapacityHeight) {
		if (!_Reallocate(width, height, false))
			_Free();
	} else if (fPixels != NULL
		&& (int64)round_up_capacity(width) * round_up_capacity(height) * 2
			<= (int64)fCapacityWidth * fCapacityHeight) {
		_Reallocate(width, height, true);
	}

	fLeft = left;
	fTop = top;
	fWidth = width;
	fHeight = height;
	return true;
}


BRect
WindowBuffer::Frame() const
{
	return BRect(fLeft, fTop, fLeft + fWidth - 1, fTop + fHeight - 1);
}


const uint8*
WindowBuffer::PixelAt(int32 x, int32 y) const
{
	return fPixels + (intptr_t)(y - fTop) * BytesPerRow()
		+ (intptr_t)(x - fLeft) * 4;
}


bool
WindowBuffer::_Reallocate(int32 width, int32 height, bool shrink)
{
	int32 capacityWidth = round_up_capacity(
		shrink ? width : max_c(width, fCapacityWidth));
	int32 capacityHeight = round_up_capacity(
		shrink ? height : max_c(height, fCapacityHeight));

	uint64 size = (uint64)capacityHeight * capacityWidth * 4;
	if (size > kMaxBufferSize)
		return false;

	size_t mapSize = page_align((size_t)size);
	uint8* pixels = (uint8*)mmap(NULL, mapSize, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (pixels == MAP_FAILED)
		return false;

	if (fPixels != NULL) {
		size_t bytes = min_c(fWidth, capacityWidth) * 4;
		int32 rows = min_c(fHeight, capacityHeight);
		for (int32 y = 0; y < rows; y++) {
			memcpy(pixels + (size_t)y * capacityWidth * 4,
				fPixels + (size_t)y * fCapacityWidth * 4, bytes);
		}
		munmap(fPixels, fMappedSize);
	}

	fPixels = pixels;
	fMappedSize = mapSize;
	fCapacityWidth = capacityWidth;
	fCapacityHeight = capacityHeight;
	return true;
}


void
WindowBuffer::_Free()
{
	if (fPixels != NULL && fMappedSize > 0)
		munmap(fPixels, fMappedSize);
	fPixels = NULL;
	fMappedSize = 0;
	fCapacityWidth = 0;
	fCapacityHeight = 0;
}


// #pragma mark - WindowBufferHWInterface


WindowBufferHWInterface::WindowBufferHWInterface(Compositor* compositor)
	:
	HWInterface(),
	fCompositor(compositor)
{
}


WindowBufferHWInterface::~WindowBufferHWInterface()
{
}


status_t
WindowBufferHWInterface::SetFrame(const BRect& frame)
{
	if (fBuffer.SetFrame(frame))
		_NotifyFrameBufferChanged();

	status_t status = fBuffer.InitCheck();
	if (status != B_OK && frame.IsValid()) {
		syslog(LOG_ERR, "app_server: no memory for a window buffer of "
			"%" B_PRId32 " x %" B_PRId32 " pixels\n",
			frame.IntegerWidth() + 1, frame.IntegerHeight() + 1);
	}
	return status;
}


status_t
WindowBufferHWInterface::Shutdown()
{
	return B_OK;
}


status_t
WindowBufferHWInterface::SetMode(const display_mode& mode)
{
	return B_UNSUPPORTED;
}


void
WindowBufferHWInterface::GetMode(display_mode* mode)
{
	if (mode != NULL)
		memset(mode, 0, sizeof(display_mode));
}


status_t
WindowBufferHWInterface::GetDeviceInfo(accelerant_device_info* info)
{
	return B_UNSUPPORTED;
}


status_t
WindowBufferHWInterface::GetModeList(display_mode** _modeList, uint32* _count)
{
	return B_UNSUPPORTED;
}


status_t
WindowBufferHWInterface::GetPixelClockLimits(display_mode* mode, uint32* _low,
	uint32* _high)
{
	return B_UNSUPPORTED;
}


status_t
WindowBufferHWInterface::GetTimingConstraints(
	display_timing_constraints* constraints)
{
	return B_UNSUPPORTED;
}


status_t
WindowBufferHWInterface::ProposeMode(display_mode* candidate,
	const display_mode* low, const display_mode* high)
{
	return B_UNSUPPORTED;
}


sem_id
WindowBufferHWInterface::RetraceSemaphore()
{
	return -1;
}


status_t
WindowBufferHWInterface::WaitForRetrace(bigtime_t timeout)
{
	return B_UNSUPPORTED;
}


status_t
WindowBufferHWInterface::SetDPMSMode(uint32 state)
{
	return B_UNSUPPORTED;
}


uint32
WindowBufferHWInterface::DPMSMode()
{
	return 0;
}


uint32
WindowBufferHWInterface::DPMSCapabilities()
{
	return 0;
}


status_t
WindowBufferHWInterface::SetBrightness(float)
{
	return B_UNSUPPORTED;
}


status_t
WindowBufferHWInterface::GetBrightness(float*)
{
	return B_UNSUPPORTED;
}


RenderingBuffer*
WindowBufferHWInterface::FrontBuffer() const
{
	return &fBuffer;
}


RenderingBuffer*
WindowBufferHWInterface::BackBuffer() const
{
	return NULL;
}


bool
WindowBufferHWInterface::IsDoubleBuffered() const
{
	return false;
}


status_t
WindowBufferHWInterface::InvalidateRegion(const BRegion& region)
{
	fCompositor->Composite(region);
	return B_OK;
}


status_t
WindowBufferHWInterface::Invalidate(const BRect& frame)
{
	BRegion region(frame);
	fCompositor->Composite(region);
	return B_OK;
}
