#pragma once

#include <stddef.h>
#include <stdint.h>

#include <pthread.h>

namespace kanso {

// One connector mode, copied out of libdrm so callers do not include it.
struct DRMDisplayMode {
	uint32_t clock_khz;
	uint16_t h_display;
	uint16_t h_sync_start;
	uint16_t h_sync_end;
	uint16_t h_total;
	uint16_t v_display;
	uint16_t v_sync_start;
	uint16_t v_sync_end;
	uint16_t v_total;
	uint32_t flags;
	bool preferred;
};

// Userspace DRM/KMS on one primary node. Two XRGB8888 dumb buffers.
// Open does not take master and does not modeset: the caller switches the
// VT to KD_GRAPHICS first, then calls SetMaster and Modeset.
//
// ImportScanout turns a client dma-buf into a scanout framebuffer. The
// dumb buffers stay. ShowScanout page-flips to that framebuffer only when
// this fd is master, and it does not program the mode.
class DRMDevice {
public:
	DRMDevice();
	~DRMDevice();

	DRMDevice(const DRMDevice&) = delete;
	DRMDevice& operator=(const DRMDevice&) = delete;

	// 0 or -errno. Closes any fd this object already holds.
	int Open(const char* path);
	void Close();
	bool IsOpen() const { return fd_ >= 0; }

	int SetMaster();
	// Gives the CRTC up to whoever takes master next, e.g. the fbdev
	// helper. Buffers and imports stay.
	int DropMaster();
	bool IsMaster() const { return master_; }
	// After SetMaster: programs the CRTC with the current mode and the
	// framebuffer this device was scanning out before DropMaster.
	int Reclaim();
	// Program the CRTC that is already driving a connected output, or the
	// first connected connector's preferred mode. Keeps that mode.
	int Modeset();
	// Light every other connected output of this card with one plain XRGB8888
	// color, at the mode it is running or else its preferred mode. Call after Modeset, as master. An
	// output that does not come up is skipped. Returns how many are lit.
	int LightOthers(uint32_t color);
	// Change the color of the outputs LightOthers lit.
	void FillOthers(uint32_t color);
	int OtherCount() const { return otherCount_; }
	// An output LightOthers lit, for a desktop of its own. It has one buffer,
	// which is always on the screen. index is 0 to OtherCount() - 1.
	bool OtherMode(int index, DRMDisplayMode* out) const;
	void* OtherPixels(int index) const;
	int OtherStride(int index) const;
	// Which monitor this is, for settings: make, model and serial number from
	// its EDID, or the connector when there is none. label is for people.
	// index -1 is this device's own output.
	bool OutputName(int index, char* id, size_t idSize, char* label,
		size_t labelSize) const;
	// In millimeters. False when the monitor does not say. index as above.
	bool OutputSize(int index, int* width, int* height) const;
	// Asks the monitor, which takes a while. index as above.
	bool OutputConnected(int index) const;
	// Light outputs that got a monitor after LightOthers. The ones that are
	// lit keep their index. Returns OtherCount().
	int LightNew(uint32_t color);
	// Read the modes of this device's own output again, for another monitor.
	void RefreshModes();
	// A monitor is back on this output, maybe another one. OtherMode,
	// OtherPixels and OtherStride may change.
	int RelightOther(int index, uint32_t color);
	// Tell the driver these pixels changed. right and bottom are inclusive.
	void PublishOther(int index, int x, int y, int right, int bottom);
	// Fill both buffers of this device's own output with one color.
	void FillOwn(uint32_t color);
	// A listed mode. On failure the previous CRTC programming stays.
	int SetMode(uint16_t width, uint16_t height, uint32_t clockKhz);

	int Width() const { return width_; }
	int Height() const { return height_; }
	int Stride() const { return stride_; }
	const char* Driver() const { return driver_; }
	// Index in drmModeRes.crtcs, for vblank flags.
	int CrtcIndex() const { return crtcIndex_; }

	void* Displayed() const;
	// Buffer the next frame is copied into. The displayed buffer when the
	// driver rejected page flips.
	void* Target() const;

	bool PageFlipSupported() const { return flipSupported_; }
	bool FlipPending() const { return flipPending_; }
	// The primary node, for a thread that waits for flip-complete events.
	int Fd() const { return fd_; }
	// Read a flip-complete event if one is queued. timeoutMs 0 does not block.
	void DrainFlip(int timeoutMs);

	// Tell the driver the pixels in Target() changed, then page-flip when
	// the driver accepts it. x,y,right,bottom are inclusive. Returns 0 or
	// -errno. -EBUSY means this request was not queued: the caller keeps
	// the damage and flips it after the flip already in flight. ENOSYS and
	// EOPNOTSUPP from drmModeDirtyFB are remembered and not retried.
	int Publish(int x, int y, int right, int bottom);

	// Import one linear dma-buf. *fb is the framebuffer id, and the caller
	// closes dmabuf. format 0 is XRGB8888. Does not modeset or take master.
	// Returns 0 or -errno. -EEXIST means this fd already has that buffer,
	// and the handle is left open.
	int ImportScanout(int dmabuf, uint32_t width, uint32_t height,
		uint32_t stride, uint32_t format, uint32_t* fb);
	// Page-flip to an imported framebuffer. -EPERM without master,
	// -ENOTSUP when the driver rejected page flips. Never calls SetCrtc.
	int ShowScanout(uint32_t fb);
	// Page-flip back to the dumb buffer that was already showing. Does not
	// swap the dumb-buffer indices.
	int HideScanout();
	// Drop an imported framebuffer. -EBUSY while it is scanning or the
	// flip in flight targets it.
	int ReleaseScanout(uint32_t fb);
	// An imported framebuffer is on the CRTC, or a flip onto or off one
	// has not finished. Desktop presents wait instead of covering it.
	bool ScanningImported() const;

	int ExportDisplayedFd() const;
	int DisplayedStride() const;
	uint64_t DisplayedSize() const;

	int WaitVBlank();

	// Kanso DPMS bits (B_DPMS_ON and the rest). -ENOTSUP when the connector
	// has no DPMS property.
	int SetDPMS(uint32_t kansoBits);
	uint32_t DPMS() const { return dpms_; }
	uint32_t DPMSCaps() const { return dpmsCaps_; }

	int ModeCount() const { return modeCount_; }
	bool ModeAt(int index, DRMDisplayMode* out) const;
	// The mode last programmed onto the CRTC.
	bool CurrentMode(DRMDisplayMode* out) const;

private:
	struct Buf {
		uint32_t handle;
		uint32_t fb;
		uint32_t pitch;
		uint64_t size;
		void* map;
	};

	struct Import {
		uint32_t handle;
		uint32_t fb;
		uint32_t width;
		uint32_t height;
		uint32_t pitch;
	};

	// An output that shows one color. It never flips.
	struct Other {
		uint32_t conn;
		uint32_t crtc;
		uint32_t dpmsProp;
		DRMDisplayMode mode;
		Buf buf;
	};

	static constexpr int kOtherCount = 7;

	// A flip completion swaps the dumb buffers only for kFlipDumb.
	enum FlipKind {
		kFlipNone = 0,
		kFlipDumb = 1,
		kFlipImport = 2,
		kFlipRestore = 3
	};

	static constexpr int kImportCount = 4;

	int ApplyMode(const DRMDisplayMode& mode, bool probeFlip);
	void DestroyBuffers();
	int CreateBuffer(uint32_t width, uint32_t height, Buf* out);
	void DestroyBuffer(Buf* buf);
	void FillBuffer(const Buf& buf, int width, int height, uint32_t color);
	int ShowOther(const Other& other);
	void DestroyOthers();
	int CreateBuffers(uint32_t width, uint32_t height);
	void ReleaseImports();
	bool HandleInUse(uint32_t handle) const;
	int FreeImport() const;
	Import* FindImport(uint32_t fb);
	void MarkDirty(int which, int x, int y, int right, int bottom);
	void CopyBuffer(int from, int to);
	void OnFlip();
	static void FlipThunk(int fd, unsigned int sequence, unsigned int tvSec,
		unsigned int tvUsec, void* data);

	int fd_;
	int width_;
	int height_;
	int stride_;
	int crtcIndex_;
	int displayed_;
	int target_;
	int modeCount_;
	uint32_t crtcId_;
	uint32_t connId_;
	uint32_t dpmsProp_;
	uint32_t dpms_;
	uint32_t dpmsCaps_;
	bool master_;
	bool flipSupported_;
	bool flipPending_;
	bool flipIgnore_;
	int flipKind_;
	uint32_t flipTargetFb_;
	uint32_t scanningFb_;
	bool dirtyUnsupported_;
	bool dirtyInvalidLogged_;
	bool flipLogged_;
	// Serializes DrainFlip. The drawing thread and the flip watch both see
	// POLLIN for one event; a blocking read in the loser never returns and
	// holds the hardware lock, so the desktop stops updating.
	pthread_mutex_t flipLock_;
	char driver_[32];
	Buf buf_[2];
	Import import_[kImportCount];
	Other other_[kOtherCount];
	int otherCount_;
	uint32_t crtcIds_[16];
	int crtcIdCount_;
	DRMDisplayMode current_;
	DRMDisplayMode modes_[64];
};

}
