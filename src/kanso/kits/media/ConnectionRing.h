// One SPSC memfd ring and one eventfd doorbell for a media connection.
// Samples live in the slot. The producer does not block when the ring is
// full: the single doorbell wakes the consumer, and a full ring returns
// B_WOULD_BLOCK. A pidfd on the peer makes the consumer stop when that
// process dies.
#ifndef KANSO_CONNECTION_RING_H
#define KANSO_CONNECTION_RING_H

#include <OS.h>

#include <stddef.h>
#include <stdint.h>

namespace kanso {
namespace media {

struct ConnectionRing {
	int		memfd;
	int		eventfd;
	int		pidfd;
	void*	map;
	size_t	mapBytes;
	uint32_t slots;
	uint32_t stride;
};

// stride is the payload bytes per slot. The mapping is as many pages as
// the header and the slots need.
status_t ring_create(uint32_t slots, uint32_t stride, ConnectionRing* out);

// Takes ownership of neither fd. The ring dups both.
status_t ring_import(int memfd, int eventfd, ConnectionRing* out);

// Header on the media_rings service. The payload is one 1024-byte slot
// (256 frames, stereo, int16). That is the ALSA period. magic is
// 0x52494e47 ("RING").
constexpr uint32_t kRingMagic = 0x52494e47;
constexpr uint32_t kRingStride = 1024;
// Mapped bytes before the first slot. ConnectionRing.cpp and the mixer
// both use this so a hello can be checked before mmap.
constexpr size_t kRingHeaderBytes = 64;

struct RingHello {
	uint32_t	magic;
	int32_t		source;
	uint32_t	stride;
	uint32_t	slots;
	uint32_t	rate;
	uint32_t	channels;
};

// pidfd_open. -1 leaves the ring without a death watch.
status_t ring_watch_peer(ConnectionRing* ring, pid_t peer);

void ring_close(ConnectionRing* ring);

// Copies size bytes into the next slot. size must be <= stride.
status_t ring_publish(ConnectionRing* ring, const void* data, size_t size);

// Blocks until a slot arrives, the peer dies, or timeoutUs elapses.
// timeoutUs < 0 waits without a deadline.
status_t ring_consume(ConnectionRing* ring, void* data, size_t capacity,
	size_t* size, bigtime_t timeoutUs);

}  // namespace media
}  // namespace kanso

#endif
