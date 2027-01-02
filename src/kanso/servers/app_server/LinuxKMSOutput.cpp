#include "LinuxKMSOutput.h"

#include "LinuxKMSHWInterface.h"
#include "RenderingBuffer.h"

#include "../../libs/hw/DRMDevice.h"

#include <new>
#include <math.h>
#include <stdlib.h>
#include <string.h>


class LinuxKMSOutput::Buffer : public RenderingBuffer {
public:
	Buffer(void* bits, int32 width, int32 height, int32 bytesPerRow)
		:
		fBits(bits),
		fWidth(width),
		fHeight(height),
		fBytesPerRow(bytesPerRow)
	{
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


LinuxKMSOutput::LinuxKMSOutput(LinuxKMSHWInterface* card,
	kanso::DRMDevice* device, int index)
	:
	fCard(card),
	fDevice(device),
	fIndex(index),
	fFront(NULL),
	fBack(NULL),
	fBackBits(NULL),
	fReleased(false)
{
	memset(&fMode, 0, sizeof(fMode));
	pthread_mutex_init(&fPresentLock, NULL);
}


LinuxKMSOutput::~LinuxKMSOutput()
{
	if (fCard != NULL)
		fCard->ForgetOutput(this);
	Shutdown();
	pthread_mutex_destroy(&fPresentLock);
}


status_t
LinuxKMSOutput::Initialize()
{
	if (fBack != NULL)
		return B_OK;
	kanso::DRMDisplayMode mode;
	if (fDevice == NULL || !fDevice->OtherMode(fIndex, &mode))
		return B_NO_INIT;
	LinuxKMSHWInterface::FillTiming(&fMode, mode);

	int32 width = mode.h_display;
	int32 height = mode.v_display;
	int32 stride = fDevice->OtherStride(fIndex);
	void* pixels = fDevice->OtherPixels(fIndex);
	if (pixels == NULL || stride < width * 4)
		return B_NO_INIT;
	fBackBits = calloc(1, (size_t)stride * (size_t)height);
	fFront = new(std::nothrow) Buffer(pixels, width, height, stride);
	fBack = new(std::nothrow) Buffer(fBackBits, width, height, stride);
	if (fBackBits == NULL || fFront == NULL || fBack == NULL) {
		Shutdown();
		return B_NO_MEMORY;
	}
	_NotifyFrameBufferChanged();
	return B_OK;
}


status_t
LinuxKMSOutput::Shutdown()
{
	pthread_mutex_lock(&fPresentLock);
	delete fFront;
	delete fBack;
	fFront = NULL;
	fBack = NULL;
	free(fBackBits);
	fBackBits = NULL;
	pthread_mutex_unlock(&fPresentLock);
	return B_OK;
}


// This monitor keeps the mode it came up with.
status_t
LinuxKMSOutput::SetMode(const display_mode& mode)
{
	if (fBack == NULL)
		return B_NO_INIT;
	if (mode.timing.h_display != fMode.timing.h_display
		|| mode.timing.v_display != fMode.timing.v_display
		|| mode.space != B_RGB32)
		return B_NOT_SUPPORTED;
	return B_OK;
}


void
LinuxKMSOutput::GetMode(display_mode* mode)
{
	if (mode != NULL)
		*mode = fMode;
}


bool
LinuxKMSOutput::GetMonitorName(BString& id, BString& label)
{
	if (fCard == NULL || fDevice == NULL)
		return false;
	char idText[64];
	char labelText[64];
	if (!fDevice->OutputName(fIndex, idText, sizeof(idText), labelText,
			sizeof(labelText)))
		return false;
	id = idText;
	label = labelText;
	return true;
}


bool
LinuxKMSOutput::GetPhysicalSize(float& width, float& height)
{
	int w;
	int h;
	if (fDevice == NULL || !fDevice->OutputSize(fIndex, &w, &h))
		return false;
	width = w;
	height = h;
	return true;
}


status_t
LinuxKMSOutput::SetViewScale(float scale)
{
	if (fBack == NULL || fFront == NULL)
		return B_NO_INIT;
	int32 width = fFront->Width();
	int32 height = fFront->Height();
	int32 stride = fFront->BytesPerRow();
	if (scale != 1) {
		width = (int32)roundf(width * scale);
		height = (int32)roundf(height * scale);
		stride = width * 4;
	}
	void* bits = calloc(1, (size_t)stride * (size_t)height);
	Buffer* back = new(std::nothrow) Buffer(bits, width, height, stride);
	if (bits == NULL || back == NULL) {
		delete back;
		free(bits);
		return B_NO_MEMORY;
	}
	pthread_mutex_lock(&fPresentLock);
	delete fBack;
	free(fBackBits);
	fBack = back;
	fBackBits = bits;
	fViewScale = scale;
	pthread_mutex_unlock(&fPresentLock);
	_NotifyFrameBufferChanged();
	return B_OK;
}


bool
LinuxKMSOutput::IsMonitorConnected()
{
	return fDevice != NULL && fDevice->OutputConnected(fIndex);
}


// Nothing shows on this monitor yet, so nobody misses the buffers meanwhile.
status_t
LinuxKMSOutput::MonitorPluggedIn()
{
	if (fCard == NULL)
		return B_NO_INIT;
	if (!LockExclusiveAccess())
		return B_ERROR;
	Shutdown();
	fViewScale = 1;
	status_t status = fCard->RelightOutput(fIndex);
	status_t ready = Initialize();
	UnlockExclusiveAccess();
	return status != B_OK ? status : ready;
}


status_t
LinuxKMSOutput::GetDeviceInfo(accelerant_device_info* info)
{
	return fCard != NULL ? fCard->GetDeviceInfo(info) : B_NO_INIT;
}


status_t
LinuxKMSOutput::GetModeList(display_mode** _modeList, uint32* _count)
{
	if (_modeList == NULL || _count == NULL)
		return B_BAD_VALUE;
	display_mode* list = new(std::nothrow) display_mode[1];
	if (list == NULL)
		return B_NO_MEMORY;
	list[0] = fMode;
	*_modeList = list;
	*_count = 1;
	return B_OK;
}


status_t
LinuxKMSOutput::GetPixelClockLimits(display_mode*, uint32*, uint32*)
{
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSOutput::GetTimingConstraints(display_timing_constraints*)
{
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSOutput::ProposeMode(display_mode* candidate, const display_mode*,
	const display_mode*)
{
	if (candidate == NULL)
		return B_BAD_VALUE;
	*candidate = fMode;
	return B_OK;
}


sem_id
LinuxKMSOutput::RetraceSemaphore()
{
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSOutput::WaitForRetrace(bigtime_t)
{
	return B_NOT_SUPPORTED;
}


// The card switches all of its monitors.
status_t
LinuxKMSOutput::SetDPMSMode(uint32)
{
	return B_NOT_SUPPORTED;
}


uint32
LinuxKMSOutput::DPMSMode()
{
	return fCard != NULL ? fCard->DPMSMode() : (uint32)B_DPMS_ON;
}


uint32
LinuxKMSOutput::DPMSCapabilities()
{
	return 0;
}


status_t
LinuxKMSOutput::SetBrightness(float)
{
	return B_NOT_SUPPORTED;
}


status_t
LinuxKMSOutput::GetBrightness(float*)
{
	return B_NOT_SUPPORTED;
}


RenderingBuffer*
LinuxKMSOutput::FrontBuffer() const
{
	return fFront;
}


RenderingBuffer*
LinuxKMSOutput::BackBuffer() const
{
	return fBack;
}


bool
LinuxKMSOutput::IsDoubleBuffered() const
{
	return true;
}


status_t
LinuxKMSOutput::CopyBackToFront(const BRect& frame)
{
	if (!frame.IsValid())
		return B_BAD_VALUE;
	pthread_mutex_lock(&fPresentLock);
	status_t status = B_NO_INIT;
	if (fReleased) {
		// Repaint() draws all of it when the screen comes back.
		status = B_OK;
	} else if (fFront != NULL && fBack != NULL && fDevice != NULL) {
		status = HWInterface::CopyBackToFront(frame);
		if (status == B_OK) {
			BRect shown = _FrontFrame(frame & (BRect)fBack->Bounds());
			fDevice->PublishOther(fIndex, (int)shown.left, (int)shown.top,
				(int)shown.right, (int)shown.bottom);
		}
	}
	pthread_mutex_unlock(&fPresentLock);
	return status;
}


void
LinuxKMSOutput::SetReleased(bool released)
{
	pthread_mutex_lock(&fPresentLock);
	fReleased = released;
	pthread_mutex_unlock(&fPresentLock);
}


void
LinuxKMSOutput::Repaint()
{
	if (!LockParallelAccess())
		return;
	if (fBack != NULL)
		CopyBackToFront((BRect)fBack->Bounds());
	UnlockParallelAccess();
}


void
LinuxKMSOutput::Detach()
{
	pthread_mutex_lock(&fPresentLock);
	fCard = NULL;
	fDevice = NULL;
	pthread_mutex_unlock(&fPresentLock);
}
