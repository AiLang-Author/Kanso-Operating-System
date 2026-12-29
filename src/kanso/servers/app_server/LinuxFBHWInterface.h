/*
 * Linux fbdev HWInterface. Front buffer is the mapped framebuffer.
 * Back buffer is kanso::FBDevice's B_RGB32 buffer. CopyBackToFront flushes
 * damaged rects through FBDevice::Flush.
 */
#ifndef LINUX_FB_HW_INTERFACE_H
#define LINUX_FB_HW_INTERFACE_H


#include "HWInterface.h"

#include "../../libs/hw/ConsoleGuard.h"
#include "../../libs/hw/FBDevice.h"

#include <stdint.h>


class LinuxFBHWInterface : public HWInterface {
public:
								LinuxFBHWInterface();
	explicit					LinuxFBHWInterface(kanso::FBDevice* borrowed);
	virtual						~LinuxFBHWInterface();

	virtual	status_t			Initialize();
	virtual	status_t			Shutdown();

	virtual	EventStream*		CreateEventStream();

	virtual	status_t			SetMode(const display_mode& mode);
	virtual	void				GetMode(display_mode* mode);
	virtual	status_t			GetDeviceInfo(accelerant_device_info* info);
	virtual	status_t			GetModeList(display_mode** _modeList,
									uint32* _count);
	virtual	status_t			GetPixelClockLimits(display_mode* mode,
									uint32* _low, uint32* _high);
	virtual	status_t			GetTimingConstraints(
									display_timing_constraints* constraints);
	virtual	status_t			ProposeMode(display_mode* candidate,
									const display_mode* low,
									const display_mode* high);
	virtual	status_t			GetPreferredMode(display_mode* mode);

	virtual	sem_id				RetraceSemaphore();
	virtual	status_t			WaitForRetrace(
									bigtime_t timeout = B_INFINITE_TIMEOUT);

	virtual	status_t			SetDPMSMode(uint32 state);
	virtual	uint32				DPMSMode();
	virtual	uint32				DPMSCapabilities();

	virtual	status_t			SetBrightness(float brightness);
	virtual	status_t			GetBrightness(float* brightness);

	virtual	int					DupFramebufferFd() const;

	virtual	RenderingBuffer*	FrontBuffer() const;
	virtual	RenderingBuffer*	BackBuffer() const;
	virtual	bool				IsDoubleBuffered() const;

protected:
	virtual	void				_CopyBackToFront(BRegion& region);

private:
	class ExternalBuffer;

			kanso::FBDevice&	Device();
	const	kanso::FBDevice&	Device() const;
			void				AdoptBuffers();
			color_space			FrontSpace() const;
			void				FillMode();
			void				MaybeRetarget();

	// ConsoleGuard is after FBDevice so text mode is restored before unmap.
			kanso::FBDevice		fDevice;
			kanso::ConsoleGuard	fConsole;
			kanso::FBDevice*	fBorrowed;
			ExternalBuffer*		fFront;
			ExternalBuffer*		fBack;
			display_mode		fMode;
			status_t			fInitStatus;
			char				fFbPath[64];
			char				fFbName[64];
			int					fFbScore;
			int64_t				fLastPickNs;
};


#endif
