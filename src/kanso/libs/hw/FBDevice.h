#pragma once

#include "PixelConvert.h"

#include <cstddef>
#include <cstdint>

namespace kanso {

// Mode reported by a read-only query. id is NUL-terminated.
struct FbMode {
	int width;
	int height;
	int bitsPerPixel;
	int lineLength;
	int xOffset;
	int yOffset;
	int redOffset;
	int redLength;
	int greenOffset;
	int greenLength;
	int blueOffset;
	int blueLength;
	int transpOffset;
	int transpLength;
	char id[17];
};

// Read FBIOGET_* only. No mode set, no mmap, no KDSETMODE.
// Returns 0 or -errno.
int QueryFramebuffer(const char* path, FbMode* out);

// fbdev back buffer. Public surface kept small so a later FBDevHWInterface
// (and a DRM/KMS backend) can wrap the same Flush(rects) shape.
//
// Status is 0 or -errno (B_FROM_POSIX_ERROR). No exceptions.
class FBDevice {
public:
	FBDevice();
	~FBDevice();

	FBDevice(const FBDevice&) = delete;
	FBDevice& operator=(const FBDevice&) = delete;

	// O_RDWR. Asks for 32 bpp BGRA. If the driver refuses, keeps the native
	// layout and Flush converts. Restores the original mode on Close.
	int Open(const char* path = "/dev/fb0");
	void Close();

	// Memory framebuffer for tests. Does not open a device and does not
	// munmap front. Flush works with fd < 0. WaitVSync returns -ENODEV.
	int AttachMemory(void* front, size_t frontLen, int width, int height,
		const NativePixelFormat& format, int lineLength);

	int Width() const { return width_; }
	int Height() const { return height_; }
	uint32_t* BackBuffer() { return back_; }
	const uint32_t* BackBuffer() const { return back_; }
	int BackBufferStride() const { return backStride_; }
	void* Front() const { return map_; }
	const NativePixelFormat& Format() const { return format_; }
	int LineLength() const { return lineLength_; }
	size_t MapLength() const { return mapLen_; }
	int BytesPerPixel() const { return bytesPerPixel_; }
	bool HasFrame() const { return back_ != nullptr && map_ != nullptr; }

	// rects == null or count <= 0 flushes the whole screen.
	int Flush(const Rect* rects, int count);
	// FBIO_WAITFORVSYNC. Callers ignore a driver that does not support it.
	int WaitVSync();

	bool IsOpen() const { return fd_ >= 0; }
	int Fd() const { return fd_; }

private:
	int fd_;
	void* map_;
	size_t mapLen_;
	uint32_t* back_;
	int width_;
	int height_;
	int lineLength_;
	int backStride_;
	int xOffset_;
	int yOffset_;
	int bytesPerPixel_;
	NativePixelFormat format_;
	bool modeChanged_;
	bool ownMap_;
	// Owns one fb_var_screeninfo, allocated in Open. Opaque here so the
	// public header does not include linux/fb.h.
	void* savedVar_;
};

}  // namespace kanso
