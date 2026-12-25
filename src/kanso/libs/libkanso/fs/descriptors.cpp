#include "fs/descriptors.h"

#include "fs/posix_status.h"
#include "fs/query_scan.h"
#include "fs/vfs_session.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <map>
#include <mutex>
#include <utility>

namespace kanso {
namespace fs {

namespace {

constexpr int kVirtualBase = 1 << 22;

std::mutex gLock;
std::map<int, std::shared_ptr<Descriptor>> gTable;
int gNextVirtual = kVirtualBase;

int
alloc_virtual_locked()
{
	for (;;) {
		int id = gNextVirtual++;
		if (gNextVirtual < kVirtualBase)
			gNextVirtual = kVirtualBase;
		if (gTable.find(id) == gTable.end())
			return id;
	}
}

}  // namespace

Descriptor::~Descriptor()
{
	if (blob_fd >= 0)
		vfs_release_document(*this);
	if (linux_fd >= 0)
		close(linux_fd);
	if (file_fd >= 0)
		close(file_fd);
}

std::shared_ptr<Descriptor>
lookup(int fd)
{
	std::lock_guard<std::mutex> guard(gLock);
	auto it = gTable.find(fd);
	if (it == gTable.end())
		return nullptr;
	return it->second;
}

int
adopt_fd(Kind kind, int linux_fd, const std::string& path, dev_t dev, ino_t ino)
{
	if (linux_fd < 0)
		return B_FILE_ERROR;
	auto descriptor = std::make_shared<Descriptor>();
	descriptor->kind = kind;
	descriptor->linux_fd = linux_fd;
	descriptor->public_fd = linux_fd;
	descriptor->path = path;
	descriptor->dev = dev;
	descriptor->ino = ino;
	std::lock_guard<std::mutex> guard(gLock);
	gTable[linux_fd] = descriptor;
	return linux_fd;
}

int
add_symlink(const std::string& path, dev_t dev, ino_t ino)
{
	auto descriptor = std::make_shared<Descriptor>();
	descriptor->kind = Kind::Symlink;
	descriptor->path = path;
	descriptor->dev = dev;
	descriptor->ino = ino;
	std::lock_guard<std::mutex> guard(gLock);
	int id = alloc_virtual_locked();
	descriptor->public_fd = id;
	gTable[id] = descriptor;
	return id;
}

int
add_query(std::shared_ptr<QueryCursor> cursor, const std::string& path, dev_t dev)
{
	auto descriptor = std::make_shared<Descriptor>();
	descriptor->kind = Kind::Query;
	descriptor->path = path;
	descriptor->dev = dev;
	descriptor->query = std::move(cursor);
	std::lock_guard<std::mutex> guard(gLock);
	int id = alloc_virtual_locked();
	descriptor->public_fd = id;
	gTable[id] = descriptor;
	return id;
}

int
add_attr_dir(int file_fd, const std::string& path, dev_t dev, ino_t ino)
{
	auto descriptor = std::make_shared<Descriptor>();
	descriptor->kind = Kind::AttrDir;
	descriptor->file_fd = file_fd;
	descriptor->path = path;
	descriptor->dev = dev;
	descriptor->ino = ino;
	std::lock_guard<std::mutex> guard(gLock);
	int id = alloc_virtual_locked();
	descriptor->public_fd = id;
	gTable[id] = descriptor;
	return id;
}

int
add_vfs_node(Kind kind, const std::string& path, dev_t dev, int64_t file_id)
{
	auto descriptor = std::make_shared<Descriptor>();
	descriptor->kind = kind;
	descriptor->path = path;
	descriptor->dev = dev;
	descriptor->ino = static_cast<ino_t>(file_id);
	descriptor->vfs_file_id = file_id;
	std::lock_guard<std::mutex> guard(gLock);
	int id = alloc_virtual_locked();
	descriptor->public_fd = id;
	gTable[id] = descriptor;
	return id;
}

status_t
close_fd(int fd)
{
	std::shared_ptr<Descriptor> descriptor;
	{
		std::lock_guard<std::mutex> guard(gLock);
		auto it = gTable.find(fd);
		if (it == gTable.end())
			return B_FILE_ERROR;
		descriptor = std::move(it->second);
		gTable.erase(it);
	}
	if (descriptor && descriptor->blob_fd >= 0)
		vfs_release_document(*descriptor);
	return B_OK;
}

int
dup_descriptor(int fd)
{
	std::shared_ptr<Descriptor> source = lookup(fd);
	if (!source)
		return B_FILE_ERROR;

	if (source->kind == Kind::Symlink)
		return add_symlink(source->path, source->dev, source->ino);

	if (source->kind == Kind::AttrDir || source->kind == Kind::Query)
		return B_FILE_ERROR;

	// VFS nodes have no kernel fd — duplicate as a virtual descriptor.
	if (source->vfs_file_id != 0 && source->linux_fd < 0) {
		int id = add_vfs_node(source->kind, source->path, source->dev,
			source->vfs_file_id);
		if (id >= 0) {
			if (auto copy = lookup(id)) {
				std::lock_guard<std::mutex> guard(copy->pos_lock);
				std::lock_guard<std::mutex> src_guard(source->pos_lock);
				copy->pos = source->pos;
			}
		}
		return id;
	}

	int cloned = -1;
	if (source->kind == Kind::Dir) {
		cloned = openat(source->linux_fd, ".",
			O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	}
	if (cloned < 0) {
		cloned = dup(source->linux_fd);
		if (cloned < 0)
			return posix_status();
		int flags = fcntl(cloned, F_GETFD);
		if (flags >= 0)
			fcntl(cloned, F_SETFD, flags | FD_CLOEXEC);
	}

	off_t pos = 0;
	{
		std::lock_guard<std::mutex> guard(source->pos_lock);
		pos = source->pos;
	}
	int id = adopt_fd(source->kind, cloned, source->path, source->dev, source->ino);
	if (id < 0) {
		close(cloned);
		return id;
	}
	if (auto copy = lookup(id)) {
		std::lock_guard<std::mutex> guard(copy->pos_lock);
		copy->pos = pos;
		copy->vfs_file_id = source->vfs_file_id;
	}
	return id;
}

void
set_descriptor_vfs_file(int fd, int64_t file_id)
{
	auto descriptor = lookup(fd);
	if (descriptor)
		descriptor->vfs_file_id = file_id;
}

int64_t
descriptor_vfs_file(int fd)
{
	auto descriptor = lookup(fd);
	if (!descriptor)
		return 0;
	return descriptor->vfs_file_id;
}

void
retarget_descriptor_paths(const std::string& from, const std::string& to)
{
	if (from.empty() || to.empty() || from == "/")
		return;
	std::lock_guard<std::mutex> guard(gLock);
	for (auto& item : gTable) {
		std::string& path = item.second->path;
		if (path == from) {
			path = to;
		} else if (path.size() > from.size()
			&& path.compare(0, from.size(), from) == 0
			&& path[from.size()] == '/') {
			path = to + path.substr(from.size());
		}
	}
}

}  // namespace fs
}  // namespace kanso
