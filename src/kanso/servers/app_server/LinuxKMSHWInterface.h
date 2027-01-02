/*
 * Linux DRM/KMS HWInterface. Two XRGB8888 dumb buffers. The back buffer
 * is B_RGB32. CopyBackToFront copies damaged rects into the buffer that
 * is not scanning out, draws the software cursor, then page-flips.
 * KANSO_HW=fbdev never constructs this class.
 */
#ifndef LINUX_KMS_HW_INTERFACE_H
#define LINUX_KMS_HW_INTERFACE_H


#include "HWInterface.h"

#include "../../libs/hw/ConsoleGuard.h"
#include "../../libs/hw/DRMDevice.h"

#include <atomic>
#include <pthread.h>


class LinuxKMSHWInterface : public HWInterface {
public:
								LinuxKMSHWInterface();
	virtual						~LinuxKMSHWInterface();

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

	virtual	void				SetOtherScreensColor(const rgb_color& color);

	virtual	int					DupFramebufferFd() const;
	virtual	int32				FramebufferStride() const;
	virtual	int32				FramebufferMapLength() const;

	virtual	RenderingBuffer*	FrontBuffer() const;
	virtual	RenderingBuffer*	BackBuffer() const;
	virtual	bool				IsDoubleBuffered() const;

	// Page-flip after the base class has drawn the software cursor.
	virtual	status_t			CopyBackToFront(const BRect& frame);

	// Client dma-buf scanout. These are not HWInterface virtuals: fbdev
	// has no drm fd. The token is the framebuffer id from ImportScanout.
	// Show page-flips only when the device is master.
			status_t			ImportScanout(int dmabuf, uint32_t width,
									uint32_t height, uint32_t stride,
									uint32_t format, uint32_t* fb);
			status_t			ShowScanout(uint32_t fb);
			status_t			HideScanout();
			status_t			ReleaseScanout(uint32_t fb);

private:
	class ExternalBuffer;

	// fDevice is declared after fConsole, so it is destroyed first.
	// Last close lets the fbdev helper take the CRTC, then KD_TEXT.
			kanso::ConsoleGuard	fConsole;
			kanso::DRMDevice	fDevice;
			// The other GPUs with a monitor. Each shows fOtherColor. They
			// follow fDevice through VT switches, sleep and DPMS, under
			// the same locks.
	static	const int			kMaxOtherDevices = 7;
			kanso::DRMDevice	fOthers[kMaxOtherDevices];
			int					fOtherCount;
			uint32				fOtherColor;
			ExternalBuffer*		fFront;
			ExternalBuffer*		fBack;
			void*				fBackBits;
			display_mode		fMode;
			BRegion				fPrev;
			BRegion				fPending;
			// Serializes fPrev and fPending. CopyBackToFront runs under the
			// parallel (read) lock, so two drawing threads can be in it at
			// once. BRegion is not safe for that. The flip thread takes the
			// exclusive lock first, then this mutex. Never take the HW lock
			// while holding it.
			pthread_mutex_t		fPresentLock;
			status_t			fInitStatus;
			thread_id			fFlipThread;
			int					fWakeRead;
			int					fWakeWrite;
			std::atomic<bool>	fFlipQuit;
			// Read end of the console's switch pipe, or -1.
			int					fSwitchRead;
			// Another VT owns the screen. Damage waits in fPending.
			bool				fReleased;

			status_t			Fail(int rc, const char* step);
			bool				AllocateBack();
			void				OpenOthers(const char* drmSysfs, int primary);
			void				FillOthers();
			void				AdoptBuffers();
			void				FillMode(const kanso::DRMDisplayMode& mode);
			void				PointFront();
			// Copy neu (plus the previous frame's damage, when flipping)
			// into the hidden buffer and page-flip. The HW interface lock
			// is already held. -EBUSY from the flip leaves neu in fPending
			// and does not change fPrev.
			status_t			Present(const BRegion& neu);
			// Suspend wipes the scanout buffers. The back buffer is ordinary
			// RAM and still holds the desktop. Copy it onto both scanout
			// buffers so the next page flip does not show the holes.
			void				RepaintAfterResume();
			// A VT switch away: drop master, then let the switch go on.
			// A switch back: take master, put the desktop on the CRTC,
			// repaint, then confirm. Both run on the flip thread.
			void				ReleaseDisplay();
			void				ReclaimDisplay();
			void				HandleSwitch();
			status_t			StartFlipThread();
			void				StopFlipThread();
			int32				FlipLoop();
	static	int32				FlipThreadEntry(void* data);
};


#endif
