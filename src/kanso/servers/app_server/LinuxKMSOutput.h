/*
 * A second monitor on a card that LinuxKMSHWInterface drives. The card has
 * one DRM file, so mode, master and sleep stay with that class. This one
 * has the pixels: a back buffer in RAM and one scanout buffer.
 */
#ifndef LINUX_KMS_OUTPUT_H
#define LINUX_KMS_OUTPUT_H


#include "HWInterface.h"

#include <pthread.h>


class LinuxKMSHWInterface;

namespace kanso {
class DRMDevice;
}


class LinuxKMSOutput : public HWInterface {
public:
								LinuxKMSOutput(LinuxKMSHWInterface* card,
									kanso::DRMDevice* device, int index);
	virtual						~LinuxKMSOutput();

	virtual	status_t			Initialize();
	virtual	status_t			Shutdown();

	virtual	status_t			SetMode(const display_mode& mode);
	virtual	void				GetMode(display_mode* mode);
	virtual	status_t			GetDeviceInfo(accelerant_device_info* info);
	virtual	bool				GetMonitorName(BString& id, BString& label);
	virtual	bool				GetPhysicalSize(float& width, float& height);
	virtual	status_t			SetViewScale(float scale);
	virtual	bool				IsMonitorConnected();
	virtual	status_t			MonitorPluggedIn();
	virtual	status_t			GetModeList(display_mode** _modeList,
									uint32* _count);
	virtual	status_t			GetPixelClockLimits(display_mode* mode,
									uint32* _low, uint32* _high);
	virtual	status_t			GetTimingConstraints(
									display_timing_constraints* constraints);
	virtual	status_t			ProposeMode(display_mode* candidate,
									const display_mode* low,
									const display_mode* high);

	virtual	sem_id				RetraceSemaphore();
	virtual	status_t			WaitForRetrace(
									bigtime_t timeout = B_INFINITE_TIMEOUT);

	virtual	status_t			SetDPMSMode(uint32 state);
	virtual	uint32				DPMSMode();
	virtual	uint32				DPMSCapabilities();

	virtual	status_t			SetBrightness(float brightness);
	virtual	status_t			GetBrightness(float* brightness);

	virtual	RenderingBuffer*	FrontBuffer() const;
	virtual	RenderingBuffer*	BackBuffer() const;
	virtual	bool				IsDoubleBuffered() const;

	virtual	status_t			CopyBackToFront(const BRect& frame);

	// Called by the card, which may hold its own locks. Nothing here takes
	// a lock of the card.
			void				SetReleased(bool released);
			void				Repaint();
	// The card is going away, and the scanout buffer with it.
			void				Detach();

private:
	class Buffer;

			LinuxKMSHWInterface* fCard;
			kanso::DRMDevice*	fDevice;
			int					fIndex;
			Buffer*				fFront;
			Buffer*				fBack;
			void*				fBackBits;
			display_mode		fMode;
			// Drawing threads share the parallel lock. This keeps their
			// copies apart.
			pthread_mutex_t		fPresentLock;
			bool				fReleased;
};


#endif
