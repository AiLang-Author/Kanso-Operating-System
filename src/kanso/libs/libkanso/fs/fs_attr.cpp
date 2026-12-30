// Typed attributes over Linux xattrs. Ported from Kanso's build libroot
// fs_attr_untyped.cpp (the non-hex name mangling) and fs_attr_xattr.h.
// Differences: tables are locked via Descriptor, missing attributes set
// errno to ENOENT (kits apply B_FROM_POSIX_ERROR), and a write at pos > 0
// read-modifies-writes instead of zeroing the prefix.
#include "fs/descriptors.h"
#include "fs/fs_attr_xattr.h"
#include "fs/path_cache.h"
#include "fs/posix_status.h"
#include "fs/vfs_session.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/xattr.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include <dirent.h>
#include <fs_attr.h>
#include <StorageDefs.h>
#include <syscalls.h>

namespace kanso {
namespace fs {

struct AttributeHeader {
	uint32 type;
};

#ifndef ENOATTR
#define ENOATTR ENODATA
#endif

static std::string
mangle_attribute_name(const char* name)
{
	// '/' -> "%\", '%' -> "%%". Same as the build libroot's default.
	std::string mangled = kAttributeNamespace;
	for (int i = 0; name[i] != '\0'; i++) {
		char c = name[i];
		if (c == '/')
			mangled += "%\\";
		else if (c == '%')
			mangled += "%%";
		else
			mangled += c;
	}
	return mangled;
}

static bool
demangle_attribute_name(const char* name, std::string& demangled)
{
	if (strncmp(name, kAttributeNamespace, kAttributeNamespaceLen) != 0)
		return false;
	name += kAttributeNamespaceLen;
	demangled.clear();
	for (int i = 0; name[i] != '\0'; i++) {
		char c = name[i];
		if (c == '%') {
			c = name[++i];
			if (c == '%')
				demangled += c;
			else if (c == '\\')
				demangled += '/';
			else
				return false;
		} else
			demangled += c;
	}
	return !demangled.empty();
}

static int
xattr_fd(const Descriptor& descriptor)
{
	if (descriptor.linux_fd >= 0)
		return descriptor.linux_fd;
	if (descriptor.file_fd >= 0)
		return descriptor.file_fd;
	return -1;
}

static void
note_missing_attribute()
{
	if (errno == ENOATTR || errno == ENODATA)
		errno = ENOENT;
}

static ssize_t
xget(const Descriptor& descriptor, const char* name, void* buffer, size_t size)
{
	int fd = xattr_fd(descriptor);
	if (fd >= 0)
		return fgetxattr(fd, name, buffer, size);
	if (descriptor.path.empty()) {
		errno = EBADF;
		return -1;
	}
	return lgetxattr(descriptor.path.c_str(), name, buffer, size);
}

static int
xset(const Descriptor& descriptor, const char* name, const void* buffer, size_t size)
{
	int fd = xattr_fd(descriptor);
	if (fd >= 0)
		return fsetxattr(fd, name, buffer, size, 0);
	if (descriptor.path.empty()) {
		errno = EBADF;
		return -1;
	}
	return lsetxattr(descriptor.path.c_str(), name, buffer, size, 0);
}

static int
xremove(const Descriptor& descriptor, const char* name)
{
	int fd = xattr_fd(descriptor);
	if (fd >= 0)
		return fremovexattr(fd, name);
	if (descriptor.path.empty()) {
		errno = EBADF;
		return -1;
	}
	return lremovexattr(descriptor.path.c_str(), name);
}

static ssize_t
xlist(const Descriptor& descriptor, char* buffer, size_t size)
{
	int fd = xattr_fd(descriptor);
	if (fd >= 0)
		return flistxattr(fd, buffer, size);
	if (descriptor.path.empty()) {
		errno = EBADF;
		return -1;
	}
	return llistxattr(descriptor.path.c_str(), buffer, size);
}

static bool
name_ok(const char* name, std::string* mangled)
{
	if (name == nullptr || name[0] == '\0') {
		errno = EINVAL;
		return false;
	}
	*mangled = mangle_attribute_name(name);
	if (mangled->size() > kXattrNameMax) {
		errno = ENAMETOOLONG;
		return false;
	}
	return true;
}

static status_t
read_raw(const Descriptor& descriptor, const std::string& mangled, std::vector<char>& out)
{
	ssize_t length = xget(descriptor, mangled.c_str(), nullptr, 0);
	if (length < 0) {
		note_missing_attribute();
		return posix_status();
	}
	if (static_cast<size_t>(length) < sizeof(AttributeHeader)) {
		errno = EIO;
		return posix_status();
	}
	if (static_cast<size_t>(length) > sizeof(AttributeHeader) + kMaxAttributeLength) {
		errno = E2BIG;
		return posix_status();
	}
	out.resize(static_cast<size_t>(length));
	ssize_t got = xget(descriptor, mangled.c_str(), out.data(), out.size());
	if (got < 0) {
		note_missing_attribute();
		return posix_status();
	}
	out.resize(static_cast<size_t>(got));
	if (out.size() < sizeof(AttributeHeader)) {
		errno = EIO;
		return posix_status();
	}
	return B_OK;
}

static status_t
write_raw(const Descriptor& descriptor, const std::string& mangled,
	const void* data, size_t size)
{
	if (xset(descriptor, mangled.c_str(), data, size) < 0)
		return posix_status();
	return B_OK;
}

static size_t
dirent_bytes(size_t nameLen, size_t bufferLeft, size_t* used)
{
	size_t raw = offsetof(struct dirent, d_name) + nameLen + 1;
	size_t aligned = (raw + 7) & ~size_t{7};
	if (raw > bufferLeft)
		return 0;
	*used = aligned <= bufferLeft ? aligned : raw;
	return *used;
}

static bool
vfs_name_ok(const char* name)
{
	if (name == nullptr || name[0] == '\0') {
		errno = EINVAL;
		return false;
	}
	if (strlen(name) >= B_FILE_NAME_LENGTH) {
		errno = ENAMETOOLONG;
		return false;
	}
	return true;
}

static std::string
absolute_leaf(int fd, const char* path)
{
	if (path == nullptr)
		return std::string();
	if (path[0] == '/')
		return normalize_path(path);
	std::string base;
	if (fd >= 0) {
		auto descriptor = lookup(fd);
		if (descriptor) {
			if (descriptor->linux_fd >= 0)
				base = fd_path(descriptor->linux_fd);
			else
				base = descriptor->path;
		}
	}
	if (base.empty())
		base = fd_path(AT_FDCWD);
	if (base.empty())
		return std::string();
	if (base == "/")
		return normalize_path(std::string("/") + path);
	return normalize_path(base + "/" + path);
}

ssize_t
read_attr_dir(Descriptor& descriptor, struct dirent* buffer, size_t bufferSize,
	uint32 maxCount)
{
	if (buffer == nullptr)
		return B_BAD_VALUE;
	if (maxCount == 0)
		return 0;

	std::lock_guard<std::mutex> guard(descriptor.attr_lock);
	if (!descriptor.listing_valid) {
		if (vfs_session_node(descriptor)) {
			std::string names;
			status_t listed = vfs_session_list_attr_names(descriptor.vfs_file_id, &names);
			if (listed != B_OK)
				return listed;
			descriptor.listing = std::move(names);
			descriptor.listing_plain = true;
		} else {
			ssize_t length = xlist(descriptor, nullptr, 0);
			if (length < 0)
				return posix_status();
			if (static_cast<size_t>(length) > kMaxAttributeListingLength) {
				errno = E2BIG;
				return posix_status();
			}
			std::vector<char> raw(static_cast<size_t>(length) + 1);
			if (length > 0) {
				ssize_t got = xlist(descriptor, raw.data(), static_cast<size_t>(length));
				if (got < 0)
					return posix_status();
				length = got;
			}
			descriptor.listing.assign(raw.data(), static_cast<size_t>(length));
			descriptor.listing_plain = false;
		}
		descriptor.listing_index = 0;
		descriptor.listing_valid = true;
	}

	ssize_t produced = 0;
	char* out = reinterpret_cast<char*>(buffer);
	size_t left = bufferSize;
	while (descriptor.listing_index < descriptor.listing.size()
		&& static_cast<uint32>(produced) < maxCount) {
		const char* name = descriptor.listing.data() + descriptor.listing_index;
		size_t remain = descriptor.listing.size() - descriptor.listing_index;
		size_t rawLen = strnlen(name, remain);
		if (rawLen == remain)
			break;
		descriptor.listing_index += rawLen + 1;

		std::string demangled;
		const char* shown = nullptr;
		size_t shownLen = 0;
		if (descriptor.listing_plain) {
			if (rawLen == 0 || rawLen >= B_FILE_NAME_LENGTH)
				continue;
			shown = name;
			shownLen = rawLen;
		} else {
			if (!demangle_attribute_name(name, demangled))
				continue;
			if (demangled.size() >= B_FILE_NAME_LENGTH)
				continue;
			shown = demangled.c_str();
			shownLen = demangled.size();
		}

		size_t used = 0;
		if (dirent_bytes(shownLen, left, &used) == 0) {
			descriptor.listing_index -= rawLen + 1;
			if (produced == 0)
				return B_BUFFER_OVERFLOW;
			return produced;
		}

		auto* entry = reinterpret_cast<struct dirent*>(out);
		memset(entry, 0, used);
		entry->d_dev = descriptor.dev;
		entry->d_pdev = descriptor.dev;
		entry->d_ino = 0;
		entry->d_pino = descriptor.ino;
		entry->d_reclen = static_cast<unsigned short>(used);
		memcpy(entry->d_name, shown, shownLen + 1);
		out += used;
		left -= used;
		produced++;
	}
	return produced;
}

void
rewind_attr_dir(Descriptor& descriptor)
{
	std::lock_guard<std::mutex> guard(descriptor.attr_lock);
	descriptor.listing_index = 0;
}

}  // namespace fs
}  // namespace kanso

namespace {

bool
symlink_type_pretend(const kanso::fs::Descriptor& descriptor, const char* attribute)
{
	return descriptor.kind == kanso::fs::Kind::Symlink
		&& attribute != nullptr
		&& strcmp(attribute, "BEOS:TYPE") == 0;
}

}  // namespace

extern "C" ssize_t
fs_read_attr(int fd, const char* attribute, uint32 /*type*/, off_t pos,
	void* buffer, size_t readBytes)
{
	if (attribute == nullptr || buffer == nullptr || pos < 0
		|| static_cast<uint64_t>(pos) + readBytes > kanso::fs::kMaxAttributeLength) {
		errno = EINVAL;
		return -1;
	}
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor) {
		errno = EBADF;
		return -1;
	}
	if (kanso::fs::vfs_session_node(*descriptor))
		return kanso::fs::vfs_session_read_attr(*descriptor, attribute, pos, buffer, readBytes);
	std::string mangled;
	if (!kanso::fs::name_ok(attribute, &mangled))
		return -1;

	std::vector<char> raw;
	if (kanso::fs::read_raw(*descriptor, mangled, raw) != B_OK)
		return -1;

	size_t payload = raw.size() - sizeof(kanso::fs::AttributeHeader);
	if (static_cast<uint64_t>(pos) > payload) {
		errno = EINVAL;
		return -1;
	}
	size_t available = payload - static_cast<size_t>(pos);
	size_t copy = available < readBytes ? available : readBytes;
	if (copy > 0) {
		memcpy(buffer, raw.data() + sizeof(kanso::fs::AttributeHeader) + pos, copy);
	}
	return static_cast<ssize_t>(copy);
}

extern "C" ssize_t
fs_write_attr(int fd, const char* attribute, uint32 type, off_t pos,
	const void* buffer, size_t writeBytes)
{
	if (attribute == nullptr || pos < 0
		|| static_cast<uint64_t>(pos) + writeBytes > kanso::fs::kMaxAttributeLength
		|| (writeBytes > 0 && buffer == nullptr)) {
		errno = EINVAL;
		return -1;
	}
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor) {
		errno = EBADF;
		return -1;
	}
	if (kanso::fs::vfs_session_node(*descriptor)) {
		return kanso::fs::vfs_session_write_attr(*descriptor, attribute, type, pos,
			buffer, writeBytes);
	}
	std::string mangled;
	if (!kanso::fs::name_ok(attribute, &mangled))
		return -1;

	std::vector<char> payload;
	std::vector<char> existing;
	if (kanso::fs::read_raw(*descriptor, mangled, existing) == B_OK) {
		payload.assign(existing.begin() + sizeof(kanso::fs::AttributeHeader), existing.end());
	} else if (errno != ENOENT) {
		if (symlink_type_pretend(*descriptor, attribute))
			return static_cast<ssize_t>(writeBytes);
		return -1;
	}

	size_t end = static_cast<size_t>(pos) + writeBytes;
	if (payload.size() < end)
		payload.resize(end, 0);
	if (writeBytes > 0)
		memcpy(payload.data() + pos, buffer, writeBytes);

	std::vector<char> stored(sizeof(kanso::fs::AttributeHeader) + payload.size());
	kanso::fs::AttributeHeader header;
	header.type = type;
	memcpy(stored.data(), &header, sizeof(header));
	if (!payload.empty())
		memcpy(stored.data() + sizeof(header), payload.data(), payload.size());

	if (kanso::fs::write_raw(*descriptor, mangled, stored.data(), stored.size()) != B_OK) {
		if (symlink_type_pretend(*descriptor, attribute))
			return static_cast<ssize_t>(writeBytes);
		return -1;
	}
	return static_cast<ssize_t>(writeBytes);
}

extern "C" int
fs_remove_attr(int fd, const char* attribute)
{
	if (attribute == nullptr) {
		errno = EINVAL;
		return -1;
	}
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor) {
		errno = EBADF;
		return -1;
	}
	if (kanso::fs::vfs_session_node(*descriptor))
		return kanso::fs::vfs_session_remove_attr(*descriptor, attribute);
	std::string mangled;
	if (!kanso::fs::name_ok(attribute, &mangled))
		return -1;
	if (kanso::fs::xremove(*descriptor, mangled.c_str()) < 0) {
		kanso::fs::note_missing_attribute();
		return -1;
	}
	return 0;
}

extern "C" int
fs_stat_attr(int fd, const char* attribute, struct attr_info* attrInfo)
{
	if (attribute == nullptr || attrInfo == nullptr) {
		errno = EINVAL;
		return -1;
	}
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor) {
		errno = EBADF;
		return -1;
	}
	if (kanso::fs::vfs_session_node(*descriptor))
		return kanso::fs::vfs_session_stat_attr(*descriptor, attribute, attrInfo);
	std::string mangled;
	if (!kanso::fs::name_ok(attribute, &mangled))
		return -1;

	std::vector<char> raw;
	if (kanso::fs::read_raw(*descriptor, mangled, raw) != B_OK)
		return -1;
	kanso::fs::AttributeHeader header;
	memcpy(&header, raw.data(), sizeof(header));
	attrInfo->type = header.type;
	attrInfo->size = static_cast<off_t>(raw.size() - sizeof(header));
	return 0;
}

extern "C" status_t
_kern_remove_attr(int fd, const char* name)
{
	if (name == nullptr)
		return B_BAD_VALUE;
	if (fs_remove_attr(fd, name) < 0)
		return kanso::fs::posix_status();
	return B_OK;
}

extern "C" status_t
_kern_rename_attr(int fromFile, const char* fromName, int toFile, const char* toName)
{
	// xattr has no rename. Copy the raw bytes, then remove the source.
	// Not atomic: a crash between the two leaves both names.
	if (fromName == nullptr || toName == nullptr)
		return B_BAD_VALUE;
	auto from = kanso::fs::lookup(fromFile);
	auto to = kanso::fs::lookup(toFile);
	if (!from || !to)
		return B_FILE_ERROR;
	if (fromFile == toFile && strcmp(fromName, toName) == 0)
		return B_OK;

	bool fromSession = kanso::fs::vfs_session_node(*from);
	bool toSession = kanso::fs::vfs_session_node(*to);
	if (fromSession || toSession) {
		if (!kanso::fs::vfs_name_ok(fromName) || !kanso::fs::vfs_name_ok(toName))
			return kanso::fs::posix_status();
		uint32 type = 0;
		std::vector<char> bytes;
		status_t moved = B_OK;
		if (fromSession) {
			moved = kanso::fs::vfs_session_load_attr(*from, fromName, &type, &bytes);
		} else {
			std::string fromX;
			if (!kanso::fs::name_ok(fromName, &fromX))
				return kanso::fs::posix_status();
			std::vector<char> raw;
			moved = kanso::fs::read_raw(*from, fromX, raw);
			if (moved == B_OK) {
				kanso::fs::AttributeHeader header;
				memcpy(&header, raw.data(), sizeof(header));
				type = header.type;
				bytes.assign(raw.begin() + sizeof(header), raw.end());
			}
		}
		if (moved != B_OK)
			return moved;
		if (toSession) {
			moved = kanso::fs::vfs_session_store_attr(*to, toName, type, bytes);
		} else {
			std::string toX;
			if (!kanso::fs::name_ok(toName, &toX))
				return kanso::fs::posix_status();
			std::vector<char> stored(sizeof(kanso::fs::AttributeHeader) + bytes.size());
			kanso::fs::AttributeHeader header;
			header.type = type;
			memcpy(stored.data(), &header, sizeof(header));
			if (!bytes.empty())
				memcpy(stored.data() + sizeof(header), bytes.data(), bytes.size());
			moved = kanso::fs::write_raw(*to, toX, stored.data(), stored.size());
		}
		if (moved != B_OK)
			return moved;
		if (fromSession) {
			if (kanso::fs::vfs_session_remove_attr(*from, fromName) != 0)
				return kanso::fs::posix_status();
		} else {
			std::string fromX;
			if (!kanso::fs::name_ok(fromName, &fromX))
				return kanso::fs::posix_status();
			if (kanso::fs::xremove(*from, fromX.c_str()) < 0)
				return kanso::fs::posix_status();
		}
		return B_OK;
	}

	std::string fromX;
	std::string toX;
	if (!kanso::fs::name_ok(fromName, &fromX) || !kanso::fs::name_ok(toName, &toX))
		return kanso::fs::posix_status();

	std::vector<char> raw;
	status_t error = kanso::fs::read_raw(*from, fromX, raw);
	if (error != B_OK)
		return error;
	error = kanso::fs::write_raw(*to, toX, raw.data(), raw.size());
	if (error != B_OK)
		return error;
	if (kanso::fs::xremove(*from, fromX.c_str()) < 0)
		return kanso::fs::posix_status();
	return B_OK;
}

// A FileTree path's attribute folder, through the links it holds. A link
// out of FileTree opens the kernel file's.
static int
open_document_attr_dir(const std::string& full, bool traverseLeafLink)
{
	std::string routed;
	status_t error = kanso::fs::vfs_route(full, traverseLeafLink, &routed);
	if (error != B_OK)
		return error;
	if (kanso::fs::vfs_document_path(routed))
		return kanso::fs::vfs_session_open_attr_path(routed);
	return _kern_open_attr_dir(-1, routed.c_str(), traverseLeafLink);
}

extern "C" int
_kern_open_attr_dir(int fd, const char* path, bool traverseLeafLink)
{
	if (fd >= 0) {
		auto base = kanso::fs::lookup(fd);
		if (base && kanso::fs::vfs_session_node(*base)) {
			if (path == nullptr)
				return kanso::fs::vfs_session_open_attr_dir(*base);
			std::string full = kanso::fs::absolute_leaf(fd, path);
			if (kanso::fs::vfs_document_path(full))
				return open_document_attr_dir(full, traverseLeafLink);
		}
	}
	if (path != nullptr) {
		std::string full = kanso::fs::absolute_leaf(fd, path);
		if (kanso::fs::vfs_document_path(full))
			return open_document_attr_dir(full, traverseLeafLink);
	}

	struct stat st;
	status_t error = _kern_read_stat(fd, path, traverseLeafLink, &st, sizeof(st));
	if (error != B_OK)
		return error;

	if (path == nullptr) {
		auto descriptor = kanso::fs::lookup(fd);
		if (!descriptor)
			return B_FILE_ERROR;
		if (descriptor->linux_fd < 0)
			return kanso::fs::add_attr_dir(-1, descriptor->path, st.st_dev, st.st_ino);
		int duped = dup(descriptor->linux_fd);
		if (duped < 0)
			return kanso::fs::posix_status();
		fcntl(duped, F_SETFD, FD_CLOEXEC);
		int id = kanso::fs::add_attr_dir(duped, descriptor->path, st.st_dev, st.st_ino);
		if (id < 0)
			close(duped);
		return id;
	}

	std::string full = kanso::fs::absolute_leaf(fd, path);
	if (full.empty())
		return B_ENTRY_NOT_FOUND;
	if (S_ISLNK(st.st_mode))
		return kanso::fs::add_attr_dir(-1, full, st.st_dev, st.st_ino);

	int dirfd = AT_FDCWD;
	if (path[0] != '/' && fd >= 0) {
		auto base = kanso::fs::lookup(fd);
		if (base && base->linux_fd >= 0)
			dirfd = base->linux_fd;
	}
	int opened = openat(dirfd, path, O_RDONLY | O_CLOEXEC);
	if (opened < 0)
		return kanso::fs::posix_status();
	int id = kanso::fs::add_attr_dir(opened, full, st.st_dev, st.st_ino);
	if (id < 0)
		close(opened);
	return id;
}

namespace {

// Kanso's fs_*_attr_dir returns a DIR whose readdir yields attribute names.
// The names live in the descriptor table, not in a Linux directory, so this
// stream is not a glibc DIR. Callers must use fs_read_attr_dir.
struct AttrDirStream {
	int fd;
	struct dirent* entry;
	size_t entry_cap;
};

DIR*
open_attr_dir_stream(int file, const char* path, bool traverse)
{
	int id = _kern_open_attr_dir(file, path, traverse);
	if (id < 0) {
		errno = id;
		return NULL;
	}
	AttrDirStream* stream = new (std::nothrow) AttrDirStream;
	if (stream == NULL) {
		_kern_close(id);
		errno = B_NO_MEMORY;
		return NULL;
	}
	stream->fd = id;
	stream->entry = NULL;
	stream->entry_cap = 0;
	return reinterpret_cast<DIR*>(stream);
}

}  // namespace

extern "C" DIR*
fs_open_attr_dir(const char* path)
{
	return open_attr_dir_stream(AT_FDCWD, path, true);
}

extern "C" DIR*
fs_lopen_attr_dir(const char* path)
{
	return open_attr_dir_stream(AT_FDCWD, path, false);
}

extern "C" DIR*
fs_fopen_attr_dir(int fd)
{
	return open_attr_dir_stream(fd, NULL, false);
}

extern "C" int
fs_close_attr_dir(DIR* dir)
{
	if (dir == NULL) {
		errno = B_BAD_VALUE;
		return B_BAD_VALUE;
	}
	AttrDirStream* stream = reinterpret_cast<AttrDirStream*>(dir);
	status_t status = _kern_close(stream->fd);
	free(stream->entry);
	delete stream;
	if (status != B_OK) {
		errno = status;
		return status;
	}
	return 0;
}

extern "C" struct dirent*
fs_read_attr_dir(DIR* dir)
{
	if (dir == NULL) {
		errno = B_BAD_VALUE;
		return NULL;
	}
	AttrDirStream* stream = reinterpret_cast<AttrDirStream*>(dir);
	auto descriptor = kanso::fs::lookup(stream->fd);
	if (!descriptor) {
		errno = B_FILE_ERROR;
		return NULL;
	}

	char buffer[offsetof(struct dirent, d_name) + B_FILE_NAME_LENGTH + 8];
	ssize_t count = kanso::fs::read_attr_dir(*descriptor,
		reinterpret_cast<struct dirent*>(buffer), sizeof(buffer), 1);
	if (count < 0) {
		errno = static_cast<int>(count);
		return NULL;
	}
	if (count == 0)
		return NULL;

	auto* source = reinterpret_cast<struct dirent*>(buffer);
	size_t bytes = source->d_reclen;
	if (bytes == 0 || bytes > sizeof(buffer)) {
		errno = B_BAD_DATA;
		return NULL;
	}
	if (stream->entry_cap < bytes) {
		struct dirent* grown = static_cast<struct dirent*>(malloc(bytes));
		if (grown == NULL) {
			errno = B_NO_MEMORY;
			return NULL;
		}
		free(stream->entry);
		stream->entry = grown;
		stream->entry_cap = bytes;
	}
	memcpy(stream->entry, source, bytes);
	return stream->entry;
}

extern "C" void
fs_rewind_attr_dir(DIR* dir)
{
	if (dir == NULL)
		return;
	AttrDirStream* stream = reinterpret_cast<AttrDirStream*>(dir);
	auto descriptor = kanso::fs::lookup(stream->fd);
	if (descriptor)
		kanso::fs::rewind_attr_dir(*descriptor);
}
