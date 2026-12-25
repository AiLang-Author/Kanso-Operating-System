// V4L2 scan and one capture thread per open camera.
// The device stays closed until a granted client starts a stream.
#ifndef KANSO_CAMERA_CAPTURE_H
#define KANSO_CAMERA_CAPTURE_H

#include "RingFormat.h"

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace kanso {
namespace camera {

struct CameraMode {
	uint32_t fourcc = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t fps = 0;
};

struct CameraDevice {
	std::string node;
	std::string id;
	std::string name;
	// USB iSerial. Empty for a camera that is not USB. Two cameras with
	// one product name get this on the end of the display name.
	std::string serial;
	std::vector<CameraMode> modes;
};

// Owns one memfd and one eventfd. Move leaves the source empty.
struct Ring {
	int memfd = -1;
	int eventfd = -1;
	CameraRingHeader* header = nullptr;
	uint8_t* base = nullptr;
	size_t map_bytes = 0;
	uint32_t slot_bytes = 0;

	Ring() = default;
	Ring(const Ring&) = delete;
	Ring& operator=(const Ring&) = delete;
	Ring(Ring&& other) noexcept;
	Ring& operator=(Ring&& other) noexcept;
	~Ring();
};

const char* fourcc_name(uint32_t fourcc);

// A node this process already streams is busy. That entry is copied
// from previous so LIST still names it.
bool scan_devices(const std::vector<CameraDevice>& previous,
	std::vector<CameraDevice>* out);

// width or height 0 selects 1280x720. fps 0 selects 30. MJPEG wins
// over YUYV at the same size. Returns null when the device has no mode
// this service can turn into I420.
const CameraMode* choose_mode(const CameraDevice& device, uint32_t width,
	uint32_t height, uint32_t fps);

bool ring_create(Ring* ring, const CameraMode& mode, const char** why);
void ring_close(Ring* ring);
void ring_publish(Ring* ring, const uint8_t* i420, size_t bytes,
	uint64_t mono_ns);

struct Feed;

// Opens node, sets the closest mode, and starts the capture thread.
// feed_mode is the size the driver accepted. Null on failure.
Feed* feed_start(const std::string& node, const CameraMode& want,
	const char** why);
// A still picture, no device. The capture thread publishes black
// I420 frame and waits. Used when KANSO_CAMERA_FIXTURE is set and the
// device id is "fixture", so a grant can be tested without a webcam.
Feed* feed_fixture(const CameraMode& mode);
const CameraMode* feed_mode(const Feed* feed);
void feed_add_ring(Feed* feed, Ring* ring);
void feed_remove_ring(Feed* feed, Ring* ring);
int feed_ring_count(Feed* feed);
bool feed_failed(const Feed* feed);
// Joins the thread, closes the device, and deletes feed.
void feed_stop(Feed* feed);

}  // namespace camera
}  // namespace kanso

#endif
