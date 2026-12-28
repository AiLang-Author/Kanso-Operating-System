/*
 * Per-window offscreen buffer and its HWInterface wrapper.
 * Based on the RenkuOS compositor by Ian Dumych (MIT).
 * Adapted for Kanso OS: mmap instead of create_area, no shadows or
 * edge blending.
 */
#ifndef WINDOW_BUFFER_H
#define WINDOW_BUFFER_H


#include <stdint.h>

#include "HWInterface.h"
#include "RenderingBuffer.h"


class Compositor;


class WindowBuffer : public RenderingBuffer {
public:
								WindowBuffer();
	virtual						~WindowBuffer();

	virtual	status_t			InitCheck() const;

	virtual	color_space			ColorSpace() const;
	virtual	void*				Bits() const;
	virtual	uint32				BytesPerRow() const;
	virtual	uint32				Width() const;
	virtual	uint32				Height() const;

			bool				SetFrame(const BRect& frame);
			BRect				Frame() const;

			const uint8*		PixelAt(int32 x, int32 y) const;

private:
			bool				_Reallocate(int32 width, int32 height,
									bool shrink);
			void				_Free();

private:
			uint8*				fPixels;
			size_t				fMappedSize;
			int32				fCapacityWidth;
			int32				fCapacityHeight;
			int32				fLeft;
			int32				fTop;
			int32				fWidth;
			int32				fHeight;
};


class WindowBufferHWInterface : public HWInterface {
public:
								WindowBufferHWInterface(
									Compositor* compositor);
	virtual						~WindowBufferHWInterface();

			status_t			SetFrame(const BRect& frame);
			const WindowBuffer&	Buffer() const { return fBuffer; }

	virtual	status_t			Initialize() { return B_OK; }
	virtual	status_t			Shutdown();

	virtual	EventStream*		CreateEventStream() { return NULL; }

	virtual	status_t			SetMode(const display_mode& mode);
	virtual	void				GetMode(display_mode* mode);

	virtual status_t			GetDeviceInfo(accelerant_device_info* info);
	virtual status_t			GetModeList(display_mode** _modeList,
									uint32* _count);
	virtual status_t			GetPixelClockLimits(display_mode* mode,
									uint32* _low, uint32* _high);
	virtual status_t			GetTimingConstraints(
									display_timing_constraints* constraints);
	virtual status_t			ProposeMode(display_mode* candidate,
									const display_mode* low,
									const display_mode* high);

	virtual sem_id				RetraceSemaphore();
	virtual status_t			WaitForRetrace(
									bigtime_t timeout = B_INFINITE_TIMEOUT);

	virtual status_t			SetDPMSMode(uint32 state);
	virtual uint32				DPMSMode();
	virtual uint32				DPMSCapabilities();

	virtual status_t			SetBrightness(float);
	virtual status_t			GetBrightness(float*);

	virtual	RenderingBuffer*	FrontBuffer() const;
	virtual	RenderingBuffer*	BackBuffer() const;
	virtual	bool				IsDoubleBuffered() const;

	virtual	status_t			InvalidateRegion(const BRegion& region);
	virtual	status_t			Invalidate(const BRect& frame);

private:
			Compositor*			fCompositor;
	mutable	WindowBuffer		fBuffer;
};


#endif
