#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "ConnectionRing.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

namespace kanso {
namespace media {

namespace {

constexpr size_t kPage = 4096;

struct Header {
	std::atomic<uint32_t> write;
	std::atomic<uint32_t> read;
	uint32_t slots;
	uint32_t stride;
};

static_assert(std::atomic<uint32_t>::is_always_lock_free,
	"ring indexes are shared across processes");
static_assert(sizeof(Header) <= kRingHeaderBytes, "ring header spills into slots");

size_t
slot_bytes(uint32_t stride)
{
	return sizeof(uint32_t) + stride;
}

Header*
header_of(ConnectionRing* ring)
{
	return static_cast<Header*>(ring->map);
}

uint8_t*
slot_at(ConnectionRing* ring, uint32_t index)
{
	uint8_t* base = static_cast<uint8_t*>(ring->map) + kRingHeaderBytes;
	return base + (index % ring->slots) * slot_bytes(ring->stride);
}

void
clear(ConnectionRing* ring)
{
	ring->memfd = -1;
	ring->eventfd = -1;
	ring->pidfd = -1;
	ring->map = nullptr;
	ring->mapBytes = 0;
	ring->slots = 0;
	ring->stride = 0;
}

status_t
mmap_fd(int memfd, ConnectionRing* ring)
{
	struct stat st;
	if (fstat(memfd, &st) != 0)
		return B_FROM_POSIX_ERROR(errno);
	if (st.st_size < static_cast<off_t>(kPage))
		return B_BAD_VALUE;

	void* mapped = mmap(nullptr, static_cast<size_t>(st.st_size),
		PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
	if (mapped == MAP_FAILED)
		return B_FROM_POSIX_ERROR(errno);
	ring->map = mapped;
	ring->mapBytes = static_cast<size_t>(st.st_size);
	return B_OK;
}

status_t
read_geometry(ConnectionRing* ring)
{
	Header* header = header_of(ring);
	ring->slots = header->slots;
	ring->stride = header->stride;
	if (ring->slots == 0 || ring->stride == 0
		|| kRingHeaderBytes + ring->slots * slot_bytes(ring->stride) > ring->mapBytes)
		return B_BAD_VALUE;
	return B_OK;
}

}  // namespace

status_t
ring_create(uint32_t slots, uint32_t stride, ConnectionRing* out)
{
	if (out == nullptr || slots == 0 || stride == 0)
		return B_BAD_VALUE;
	size_t bytes = kRingHeaderBytes + static_cast<size_t>(slots) * slot_bytes(stride);
	if (bytes > 256 * 1024)
		return B_BAD_VALUE;
	size_t mapBytes = (bytes + kPage - 1) & ~(kPage - 1);

	clear(out);
	int memfd = memfd_create("kanso-ring", MFD_CLOEXEC);
	if (memfd < 0)
		return B_FROM_POSIX_ERROR(errno);
	if (ftruncate(memfd, static_cast<off_t>(mapBytes)) != 0) {
		status_t error = B_FROM_POSIX_ERROR(errno);
		close(memfd);
		return error;
	}

	int doorbell = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (doorbell < 0) {
		status_t error = B_FROM_POSIX_ERROR(errno);
		close(memfd);
		return error;
	}

	out->memfd = memfd;
	out->eventfd = doorbell;
	status_t error = mmap_fd(memfd, out);
	if (error != B_OK) {
		ring_close(out);
		return error;
	}

	Header* header = header_of(out);
	header->write.store(0, std::memory_order_relaxed);
	header->read.store(0, std::memory_order_relaxed);
	header->slots = slots;
	header->stride = stride;
	out->slots = slots;
	out->stride = stride;
	return B_OK;
}

status_t
ring_import(int memfd, int eventfd, ConnectionRing* out)
{
	if (out == nullptr || memfd < 0 || eventfd < 0)
		return B_BAD_VALUE;
	clear(out);
	int mem = dup(memfd);
	int door = dup(eventfd);
	if (mem < 0 || door < 0) {
		status_t error = B_FROM_POSIX_ERROR(errno);
		if (mem >= 0)
			close(mem);
		if (door >= 0)
			close(door);
		return error;
	}
	out->memfd = mem;
	out->eventfd = door;
	status_t error = mmap_fd(mem, out);
	if (error == B_OK)
		error = read_geometry(out);
	if (error != B_OK)
		ring_close(out);
	return error;
}

status_t
ring_watch_peer(ConnectionRing* ring, pid_t peer)
{
	if (ring == nullptr || peer <= 0)
		return B_BAD_VALUE;
	if (ring->pidfd >= 0) {
		close(ring->pidfd);
		ring->pidfd = -1;
	}
	int fd = static_cast<int>(syscall(SYS_pidfd_open, peer, 0));
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	ring->pidfd = fd;
	return B_OK;
}

void
ring_close(ConnectionRing* ring)
{
	if (ring == nullptr)
		return;
	if (ring->map != nullptr)
		munmap(ring->map, ring->mapBytes);
	if (ring->memfd >= 0)
		close(ring->memfd);
	if (ring->eventfd >= 0)
		close(ring->eventfd);
	if (ring->pidfd >= 0)
		close(ring->pidfd);
	clear(ring);
}

status_t
ring_publish(ConnectionRing* ring, const void* data, size_t size)
{
	if (ring == nullptr || ring->map == nullptr || (data == nullptr && size > 0))
		return B_BAD_VALUE;
	if (size > ring->stride)
		return B_BAD_VALUE;

	Header* header = header_of(ring);
	uint32_t write = header->write.load(std::memory_order_relaxed);
	uint32_t read = header->read.load(std::memory_order_acquire);
	if (write - read >= ring->slots)
		return B_WOULD_BLOCK;

	uint8_t* slot = slot_at(ring, write);
	uint32_t stored = static_cast<uint32_t>(size);
	memcpy(slot, &stored, sizeof(stored));
	if (size > 0)
		memcpy(slot + sizeof(stored), data, size);

	header->write.store(write + 1, std::memory_order_release);
	uint64_t one = 1;
	if (::write(ring->eventfd, &one, sizeof(one)) < 0 && errno != EAGAIN)
		return B_FROM_POSIX_ERROR(errno);
	return B_OK;
}

status_t
ring_consume(ConnectionRing* ring, void* data, size_t capacity, size_t* size,
	bigtime_t timeoutUs)
{
	if (ring == nullptr || ring->map == nullptr || size == nullptr)
		return B_BAD_VALUE;

	Header* header = header_of(ring);
	for (;;) {
		uint32_t read = header->read.load(std::memory_order_relaxed);
		uint32_t write = header->write.load(std::memory_order_acquire);
		if (write != read) {
			uint8_t* slot = slot_at(ring, read);
			uint32_t stored = 0;
			memcpy(&stored, slot, sizeof(stored));
			if (stored > ring->stride)
				return B_BAD_DATA;
			if (data != nullptr && stored > 0) {
				if (capacity < stored)
					return B_BUFFER_OVERFLOW;
				memcpy(data, slot + sizeof(stored), stored);
			}
			*size = stored;
			header->read.store(read + 1, std::memory_order_release);
			return B_OK;
		}

		pollfd fds[2];
		int count = 0;
		fds[count].fd = ring->eventfd;
		fds[count].events = POLLIN;
		fds[count].revents = 0;
		count++;
		if (ring->pidfd >= 0) {
			fds[count].fd = ring->pidfd;
			fds[count].events = POLLIN;
			fds[count].revents = 0;
			count++;
		}

		int waitMs = -1;
		if (timeoutUs == 0)
			waitMs = 0;
		else if (timeoutUs > 0)
			waitMs = static_cast<int>((timeoutUs + 999) / 1000);

		int ready = poll(fds, count, waitMs);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return B_FROM_POSIX_ERROR(errno);
		}
		if (ready == 0)
			return timeoutUs == 0 ? B_WOULD_BLOCK : B_TIMED_OUT;

		if (ring->pidfd >= 0 && (fds[count - 1].revents & POLLIN) != 0) {
			uint32_t again = header->write.load(std::memory_order_acquire);
			if (again == header->read.load(std::memory_order_relaxed))
				return B_CANCELED;
		}

		if ((fds[0].revents & POLLIN) != 0) {
			uint64_t drained = 0;
			while (::read(ring->eventfd, &drained, sizeof(drained)) > 0)
				;
		}
	}
}

}  // namespace media
}  // namespace kanso
