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


class LinuxKMSOutput;


class LinuxKMSHWInterface : public HWInterface {
public:
	// With no argument: the card behind fb0, which also owns the console.
	// Otherwise another card, which follows primary through VT switches
	// and DPMS. Every card watches for sleep itself.
								LinuxKMSHWInterface();
								LinuxKMSHWInterface(
									LinuxKMSHWInterface* primary, int card);
	virtual						~LinuxKMSHWInterface();

	virtual	status_t			Initialize();
	virtual	status_t			Shutdown();

	virtual	EventStream*		CreateEventStream();

	virtual	status_t			SetMode(const display_mode& mode);
	virtual	void				GetMode(display_mode* mode);
	virtual	status_t			GetDeviceInfo(accelerant_device_info* info);
	virtual	bool				GetMonitorName(BString& id, BString& label);
	virtual	bool				GetPhysicalSize(float& width, float& height);
	virtual	status_t			SetViewScale(float scale);
	virtual	bool				IsMonitorConnected();
	virtual	status_t			MonitorPluggedIn();
	virtual	bool				CanChangeMonitors();
			// for LinuxKMSOutput, which must not hold its own locks
			// for drawing while it calls this
			status_t			RelightOutput(int index);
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

	// The other monitors: this card's own, and for the primary also every
	// other card with a monitor. They are not initialized yet.
	virtual	void				CreateOtherScreens(
									BObjectList<HWInterface>& list);
			void				ForgetOutput(LinuxKMSOutput* output);

	static	void				FillTiming(display_mode* mode,
									const kanso::DRMDisplayMode& source);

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
	static	const int			kMaxOthers = 7;
			// NULL for the primary itself.
			LinuxKMSHWInterface* fPrimary;
			int					fCardNumber;
			// Screens own these. Each one removes itself when it goes.
			// Locks are taken from the primary to a card to an output.
			LinuxKMSHWInterface* fCards[kMaxOthers];
			LinuxKMSOutput*		fOutputs[kMaxOthers];
			ExternalBuffer*		fFront;
			ExternalBuffer*		fBack;
			void*				fBackBits;
			int					fBackWidth;
			int					fBackHeight;
			int					fBackStride;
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
			void				ReleaseCard();
			void				ReclaimCard();
			void				HandleSwitch();
			status_t			StartFlipThread();
			void				StopFlipThread();
			int32				FlipLoop();
	static	int32				FlipThreadEntry(void* data);
};


#endif
