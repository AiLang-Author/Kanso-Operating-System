#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "area/kanso_area.h"
#include "thread/team.h"

#include "core/IdTable.h"

#include <OS.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

namespace {

constexpr uint32 kAllowedProtection = B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA
	| B_STACK_AREA | B_CLONEABLE_AREA;

struct Backing {
	size_t size = 0;
};

struct Area {
	int32_t id = -1;
	std::shared_ptr<Backing> backing;
	int fd = -1;
	void* address = nullptr;
	uint32 lock = B_NO_LOCK;
	uint32 protection = 0;
	char name[B_OS_NAME_LENGTH] = {};
};

struct State {
	std::mutex mu;
	kanso::IdTable<Area> ids;
};

// fork() copies this table, including a mutex locked by a thread that
// does not exist in the child and a map that thread may have been
// updating. The next walk loads a non-canonical node pointer: general
// protection fault, error 0. The child installs an empty table and does
// not delete the inherited one.
std::atomic<State*> gAreas{nullptr};

void
AbandonAreasInChild()
{
	State* fresh = new (std::nothrow) State();
	if (fresh == nullptr)
		return;
	gAreas.store(fresh, std::memory_order_release);
}

void
EnsureAreas()
{
	if (gAreas.load(std::memory_order_acquire) != nullptr)
		return;
	static std::mutex initMu;
	std::lock_guard<std::mutex> lock(initMu);
	if (gAreas.load(std::memory_order_relaxed) != nullptr)
		return;
	// glibc registers its malloc handler first. Child handlers run in
	// registration order, so this one may allocate.
	pthread_atfork(nullptr, nullptr, AbandonAreasInChild);
	gAreas.store(new State(), std::memory_order_release);
}

State&
state()
{
	EnsureAreas();
	return *gAreas.load(std::memory_order_acquire);
}

struct AreasEarly {
	AreasEarly() { EnsureAreas(); }
} gAreasEarly;

status_t
posix_error()
{
	return B_FROM_POSIX_ERROR(errno);
}

void
set_name(char* dst, const char* src)
{
	if (src == nullptr)
		src = "";
	size_t n = 0;
	while (src[n] != '\0' && n + 1 < B_OS_NAME_LENGTH) {
		dst[n] = src[n];
		n++;
	}
	dst[n] = '\0';
}

int
dup_cloexec(int fd)
{
	int n = fcntl(fd, F_DUPFD_CLOEXEC, 0);
	if (n >= 0)
		return n;
	n = dup(fd);
	if (n >= 0)
		fcntl(n, F_SETFD, FD_CLOEXEC);
	return n;
}

int
protection_to_prot(uint32 protection)
{
	if ((protection & ~kAllowedProtection) != 0)
		return -1;
	int prot = 0;
	if ((protection & B_READ_AREA) != 0)
		prot |= PROT_READ;
	if ((protection & B_WRITE_AREA) != 0)
		prot |= PROT_WRITE;
	if ((protection & B_EXECUTE_AREA) != 0)
		prot |= PROT_EXEC;
	if (prot == 0)
		prot = PROT_NONE;
	return prot;
}

bool
page_multiple(size_t size)
{
	return size != 0 && (size & (B_PAGE_SIZE - 1)) == 0;
}

bool
page_aligned(uintptr_t address)
{
	return (address & (B_PAGE_SIZE - 1)) == 0;
}

struct MapRange {
	uintptr_t start;
	uintptr_t end;
};

bool
read_maps(std::vector<MapRange>& ranges)
{
	FILE* file = fopen("/proc/self/maps", "r");
	if (file == nullptr)
		return false;
	char line[512];
	while (fgets(line, sizeof(line), file) != nullptr) {
		unsigned long long start = 0;
		unsigned long long end = 0;
		if (sscanf(line, "%llx-%llx", &start, &end) == 2 && end > start)
			ranges.push_back(MapRange{static_cast<uintptr_t>(start),
				static_cast<uintptr_t>(end)});
	}
	fclose(file);
	std::sort(ranges.begin(), ranges.end(),
		[](const MapRange& a, const MapRange& b) { return a.start < b.start; });
	return true;
}

/* First free page-aligned gap of `size` bytes at or above `hint`. */
void*
find_gap(uintptr_t hint, size_t size)
{
	const uintptr_t kLimit = 0x00007ffffffff000ULL;
	if (hint < B_PAGE_SIZE)
		hint = B_PAGE_SIZE;
	hint = (hint + B_PAGE_SIZE - 1) & ~(uintptr_t)(B_PAGE_SIZE - 1);
	if (hint >= kLimit || size > kLimit - hint)
		return nullptr;

	std::vector<MapRange> ranges;
	if (!read_maps(ranges))
		return nullptr;

	uintptr_t cursor = hint;
	for (const MapRange& range : ranges) {
		if (range.end <= cursor)
			continue;
		if (range.start > cursor) {
			uintptr_t gapEnd = range.start < kLimit ? range.start : kLimit;
			if (gapEnd > cursor && gapEnd - cursor >= size)
				return reinterpret_cast<void*>(cursor);
		}
		uintptr_t next = range.end;
		next = (next + B_PAGE_SIZE - 1) & ~(uintptr_t)(B_PAGE_SIZE - 1);
		if (next > cursor)
			cursor = next;
		if (cursor >= kLimit)
			return nullptr;
	}
	if (kLimit - cursor >= size)
		return reinterpret_cast<void*>(cursor);
	return nullptr;
}

status_t
map_fd(int fd, size_t size, uint32 addressSpec, void** addressInOut, int prot,
	void*& mapped)
{
	if (addressInOut == nullptr)
		return B_BAD_VALUE;

	int flags = MAP_SHARED;
	void* hint = nullptr;

	switch (addressSpec) {
		case B_ANY_ADDRESS:
		case B_RANDOMIZED_ANY_ADDRESS:
			hint = nullptr;
			break;
		case B_EXACT_ADDRESS: {
			uintptr_t exact = reinterpret_cast<uintptr_t>(*addressInOut);
			if (exact == 0 || !page_aligned(exact))
				return B_BAD_VALUE;
			if (size > UINTPTR_MAX - exact)
				return B_BAD_VALUE;
			hint = *addressInOut;
			flags |= MAP_FIXED_NOREPLACE;
			break;
		}
		case B_BASE_ADDRESS: {
			uintptr_t base = reinterpret_cast<uintptr_t>(*addressInOut);
			void* gap = find_gap(base, size);
			if (gap == nullptr)
				return B_NO_MEMORY;
			hint = gap;
			flags |= MAP_FIXED_NOREPLACE;
			break;
		}
		case B_ANY_KERNEL_ADDRESS:
		case B_CLONE_ADDRESS:
			return B_BAD_VALUE;
		default:
			return B_BAD_VALUE;
	}

	void* result = mmap(hint, size, prot, flags, fd, 0);
	if (result == MAP_FAILED) {
		/* Occupied B_EXACT_ADDRESS is B_BAD_VALUE (VMUserAddressSpace). */
		if (addressSpec == B_EXACT_ADDRESS && errno == EEXIST)
			return B_BAD_VALUE;
		if (errno == ENOMEM)
			return B_NO_MEMORY;
		return posix_error();
	}
	if (addressSpec == B_BASE_ADDRESS
		&& reinterpret_cast<uintptr_t>(result)
			< reinterpret_cast<uintptr_t>(*addressInOut)) {
		munmap(result, size);
		return B_NO_MEMORY;
	}
	mapped = result;
	return B_OK;
}

void
discard_mapping(void* mapped, size_t size, int fd)
{
	if (mapped != nullptr && mapped != MAP_FAILED)
		munmap(mapped, size);
	if (fd >= 0)
		close(fd);
}

status_t
insert_area(const std::shared_ptr<Area>& area, void** addressOut)
{
	int32_t id = state().ids.Add(area);
	if (id < 0) {
		discard_mapping(area->address, area->backing->size, area->fd);
		area->fd = -1;
		area->address = nullptr;
		return B_NO_MEMORY;
	}
	area->id = id;
	*addressOut = area->address;
	return id;
}

uint32
share_count_locked(const std::shared_ptr<Backing>& backing)
{
	uint32 count = 0;
	int32_t cookie = 0;
	while (std::shared_ptr<Area> area = state().ids.NextAfter(&cookie)) {
		if (area->backing == backing)
			count++;
	}
	return count;
}

void
fill_info_locked(const Area& area, area_info* info)
{
	memset(info, 0, sizeof(*info));
	info->area = area.id;
	memcpy(info->name, area.name, B_OS_NAME_LENGTH);
	info->size = area.backing->size;
	info->lock = area.lock;
	info->protection = area.protection;
	info->team = static_cast<team_id>(kanso::Team());
	info->ram_size = area.lock == B_FULL_LOCK
		? static_cast<uint32>(std::min(area.backing->size,
			static_cast<size_t>(UINT32_MAX)))
		: 0;
	info->copy_count = share_count_locked(area.backing);
	info->address = area.address;
}

bool
current_team(team_id team)
{
	return team == B_CURRENT_TEAM || team == static_cast<team_id>(kanso::Team());
}

std::vector<std::shared_ptr<Area>>
areas_sharing_locked(const std::shared_ptr<Backing>& backing)
{
	std::vector<std::shared_ptr<Area>> group;
	int32_t cookie = 0;
	while (std::shared_ptr<Area> area = state().ids.NextAfter(&cookie)) {
		if (area->backing == backing)
			group.push_back(area);
	}
	return group;
}

}  // namespace

extern "C" area_id
create_area(const char* name, void** startAddress, uint32 addressSpec,
	size_t size, uint32 lock, uint32 protection)
{
	if (name == nullptr || startAddress == nullptr || !page_multiple(size))
		return B_BAD_VALUE;
	if (lock != B_NO_LOCK && lock != B_LAZY_LOCK && lock != B_FULL_LOCK
		&& lock != B_CONTIGUOUS) {
		return B_BAD_VALUE;
	}
	/* Contiguous physical pages are a kernel-only request. */
	if (lock == B_CONTIGUOUS)
		return B_NOT_SUPPORTED;

	int prot = protection_to_prot(protection);
	if (prot < 0)
		return B_BAD_VALUE;

	char memname[B_OS_NAME_LENGTH];
	set_name(memname, name[0] != '\0' ? name : "area");
	int fd = memfd_create(memname, MFD_CLOEXEC);
	if (fd < 0)
		return posix_error();
	if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
		status_t error = posix_error();
		close(fd);
		return error;
	}

	void* mapped = nullptr;
	status_t error = map_fd(fd, size, addressSpec, startAddress, prot, mapped);
	if (error != B_OK) {
		close(fd);
		return error;
	}

	if (lock == B_FULL_LOCK) {
		if (mlock(mapped, size) != 0) {
			error = posix_error();
			discard_mapping(mapped, size, fd);
			return error;
		}
	}

	auto backing = std::make_shared<Backing>();
	backing->size = size;
	auto area = std::make_shared<Area>();
	area->backing = backing;
	area->fd = fd;
	area->address = mapped;
	area->lock = lock;
	area->protection = protection;
	set_name(area->name, name);

	std::lock_guard<std::mutex> guard(state().mu);
	return insert_area(area, startAddress);
}

extern "C" area_id
clone_area(const char* name, void** destAddress, uint32 addressSpec,
	uint32 protection, area_id source)
{
	if (name == nullptr || destAddress == nullptr)
		return B_BAD_VALUE;
	/* Same address as the source is already occupied in this process. */
	if (addressSpec == B_CLONE_ADDRESS)
		return B_BAD_VALUE;

	int prot = protection_to_prot(protection);
	if (prot < 0)
		return B_BAD_VALUE;

	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> src = state().ids.Lookup(source);
	if (src == nullptr)
		return B_BAD_VALUE;

	int fd = dup_cloexec(src->fd);
	if (fd < 0)
		return posix_error();

	void* mapped = nullptr;
	size_t size = src->backing->size;
	status_t error = map_fd(fd, size, addressSpec, destAddress, prot, mapped);
	if (error != B_OK) {
		close(fd);
		return error;
	}
	if (src->lock == B_FULL_LOCK && mlock(mapped, size) != 0) {
		error = posix_error();
		discard_mapping(mapped, size, fd);
		return error;
	}

	auto area = std::make_shared<Area>();
	area->backing = src->backing;
	area->fd = fd;
	area->address = mapped;
	area->lock = src->lock;
	area->protection = protection;
	set_name(area->name, name);
	return insert_area(area, destAddress);
}

extern "C" area_id
kanso_area_import(int fd, const char* name, void** address, uint32 addressSpec,
	uint32 protection)
{
	if (fd < 0 || name == nullptr || address == nullptr)
		return B_BAD_VALUE;
	int prot = protection_to_prot(protection);
	if (prot < 0)
		return B_BAD_VALUE;

	struct stat st;
	if (fstat(fd, &st) != 0)
		return posix_error();
	if (st.st_size <= 0 || !page_multiple(static_cast<size_t>(st.st_size)))
		return B_BAD_VALUE;
	size_t size = static_cast<size_t>(st.st_size);

	int owned = dup_cloexec(fd);
	if (owned < 0)
		return posix_error();

	void* mapped = nullptr;
	status_t error = map_fd(owned, size, addressSpec, address, prot, mapped);
	if (error != B_OK) {
		close(owned);
		return error;
	}

	auto backing = std::make_shared<Backing>();
	backing->size = size;
	auto area = std::make_shared<Area>();
	area->backing = backing;
	area->fd = owned;
	area->address = mapped;
	area->lock = B_NO_LOCK;
	area->protection = protection;
	set_name(area->name, name);

	std::lock_guard<std::mutex> guard(state().mu);
	return insert_area(area, address);
}

extern "C" int
kanso_area_fd(area_id id)
{
	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> area = state().ids.Lookup(id);
	if (area == nullptr)
		return B_BAD_VALUE;
	return area->fd;
}

extern "C" area_id
find_area(const char* name)
{
	if (name == nullptr)
		return B_BAD_VALUE;
	std::lock_guard<std::mutex> guard(state().mu);
	int32_t cookie = 0;
	while (std::shared_ptr<Area> area = state().ids.NextAfter(&cookie)) {
		if (strcmp(area->name, name) == 0)
			return area->id;
	}
	return B_NAME_NOT_FOUND;
}

extern "C" area_id
area_for(void* address)
{
	uintptr_t needle = reinterpret_cast<uintptr_t>(address);
	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> best;
	size_t bestSize = 0;
	int32_t cookie = 0;
	while (std::shared_ptr<Area> area = state().ids.NextAfter(&cookie)) {
		uintptr_t base = reinterpret_cast<uintptr_t>(area->address);
		size_t size = area->backing->size;
		if (needle < base || needle >= base + size)
			continue;
		if (best == nullptr || size < bestSize) {
			best = area;
			bestSize = size;
		}
	}
	if (best == nullptr)
		return B_ERROR;
	return best->id;
}

extern "C" status_t
delete_area(area_id id)
{
	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> area = state().ids.Remove(id);
	if (area == nullptr)
		return B_BAD_VALUE;
	if (area->address != nullptr)
		munmap(area->address, area->backing->size);
	if (area->fd >= 0)
		close(area->fd);
	area->fd = -1;
	area->address = nullptr;
	return B_OK;
}

extern "C" status_t
resize_area(area_id id, size_t newSize)
{
	if (!page_multiple(newSize))
		return B_BAD_VALUE;

	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> area = state().ids.Lookup(id);
	if (area == nullptr)
		return B_BAD_VALUE;

	std::shared_ptr<Backing> backing = area->backing;
	size_t oldSize = backing->size;
	if (newSize == oldSize)
		return B_OK;

	std::vector<std::shared_ptr<Area>> group = areas_sharing_locked(backing);
	if (newSize > oldSize) {
		if (ftruncate(area->fd, static_cast<off_t>(newSize)) != 0)
			return posix_error();
		std::vector<std::shared_ptr<Area>> grown;
		for (const std::shared_ptr<Area>& member : group) {
			void* moved = mremap(member->address, oldSize, newSize, 0);
			if (moved == MAP_FAILED || moved != member->address) {
				if (moved != MAP_FAILED && moved != member->address)
					mremap(moved, newSize, oldSize, 0);
				for (const std::shared_ptr<Area>& done : grown)
					mremap(done->address, newSize, oldSize, 0);
				ftruncate(area->fd, static_cast<off_t>(oldSize));
				return B_ERROR;
			}
			grown.push_back(member);
		}
		backing->size = newSize;
		return B_OK;
	}

	for (const std::shared_ptr<Area>& member : group) {
		void* moved = mremap(member->address, oldSize, newSize, 0);
		if (moved == MAP_FAILED || moved != member->address) {
			if (moved != MAP_FAILED && moved != member->address) {
				void* back = mremap(moved, newSize, oldSize, 0);
				if (back == MAP_FAILED)
					member->address = moved;
			}
			return moved == MAP_FAILED ? posix_error() : B_ERROR;
		}
	}
	if (ftruncate(area->fd, static_cast<off_t>(newSize)) != 0)
		return posix_error();
	backing->size = newSize;
	return B_OK;
}

extern "C" status_t
set_area_protection(area_id id, uint32 newProtection)
{
	int prot = protection_to_prot(newProtection);
	if (prot < 0)
		return B_BAD_VALUE;

	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> area = state().ids.Lookup(id);
	if (area == nullptr)
		return B_BAD_VALUE;
	if (mprotect(area->address, area->backing->size, prot) != 0)
		return posix_error();
	area->protection = newProtection;
	return B_OK;
}

extern "C" status_t
_get_area_info(area_id id, area_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(area_info))
		return B_BAD_VALUE;
	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> area = state().ids.Lookup(id);
	if (area == nullptr)
		return B_BAD_VALUE;
	fill_info_locked(*area, info);
	return B_OK;
}

extern "C" status_t
_get_next_area_info(team_id team, ssize_t* cookie, area_info* info, size_t size)
{
	if (cookie == nullptr || info == nullptr || size != sizeof(area_info))
		return B_BAD_VALUE;
	if (!current_team(team))
		return B_BAD_TEAM_ID;

	uintptr_t start = static_cast<uintptr_t>(*cookie);
	std::lock_guard<std::mutex> guard(state().mu);
	std::shared_ptr<Area> best;
	int32_t scan = 0;
	while (std::shared_ptr<Area> area = state().ids.NextAfter(&scan)) {
		uintptr_t base = reinterpret_cast<uintptr_t>(area->address);
		if (base < start)
			continue;
		if (best == nullptr
			|| base < reinterpret_cast<uintptr_t>(best->address)) {
			best = area;
		}
	}
	if (best == nullptr)
		return B_ENTRY_NOT_FOUND;
	fill_info_locked(*best, info);
	*cookie = static_cast<ssize_t>(
		reinterpret_cast<uintptr_t>(best->address) + 1);
	return B_OK;
}
