// Shared frame ring for kanso-camera and Iceweasel's kanso capture.
// One memfd: this header, then slot_count I420 frames.
// The writer fills a slot and its mono_ns entry, then release-stores
// write_index. write_index is the count of frames published. The latest
// slot is (write_index - 1) % slot_count. A slow reader misses frames.
// mono_ns is CLOCK_MONOTONIC nanoseconds, the same clock the media
// DeviceClock calls real time.
// format 1 is I420. stride is the Y plane stride and equals width.
// Slot bytes are stride * height + 2 * (stride / 2) * (height / 2):
// Y, then U, then V. An eventfd increments by one after each publish.
#ifndef KANSO_CAMERA_RING_FORMAT_H
#define KANSO_CAMERA_RING_FORMAT_H

#include <stdint.h>

namespace kanso {
namespace camera {

constexpr uint32_t kRingMagic = 0x4d41434bu;
constexpr uint32_t kRingFormatI420 = 1;
constexpr uint32_t kRingSlots = 3;

struct CameraRingHeader {
	uint32_t magic;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint32_t slot_count;
	uint32_t slot_bytes;
	uint32_t write_index;
	uint64_t mono_ns[kRingSlots];
};

static_assert(sizeof(CameraRingHeader) == 56, "camera ring header grew");

}  // namespace camera
}  // namespace kanso

#endif
