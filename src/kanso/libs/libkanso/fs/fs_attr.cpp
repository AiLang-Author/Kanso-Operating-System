// Typed attributes over Linux xattrs. Ported from Kanso's build libroot
// fs_attr_untyped.cpp (the non-hex name mangling) and fs_attr_xattr.h.
// Differences: tables are locked via Descriptor, missing attributes set
// errno to ENOENT (kits apply B_FROM_POSIX_ERROR), and a write at pos > 0
// read-modifies-writes instead of zeroing the prefix.
#include "fs/descriptors.h"
#include "fs/filetree_api.h"
#include "fs/filetree_hook.h"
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

// AILang Array header: [magic:8][capacity:8][size:8][data:8]
// AILang Hash header: [magic:8][capacity:8][size:8][entries:8]...
// Hash slot: [hash:8][key:8][value:8][pad:8]. hash 0 empty, hash -1 tombstone.
// ListAttrs values are C strings. Copied out before PG_DestroyResult.
constexpr int64_t kAilangArrayMagic = 7133856912LL;
constexpr int64_t kAilangHashMagic = 8244561397LL;

static const struct FileTreeAPI* gFileTreeAPI = nullptr;
static thread_local int64_t tl_vfs_conn = 0;

static bool
read_i64(const void* base, size_t offset, int64_t* out)
{
	if (base == nullptr || out == nullptr)
		return false;
	memcpy(out, static_cast<const char*>(base) + offset, sizeof(*out));
	return true;
}

static bool
vfs_live(const Descriptor& descriptor)
{
	if (descriptor.vfs_file_id == 0)
		return false;
	return gFileTreeAPI != nullptr && tl_vfs_conn != 0;
}

static bool
hash_cstr(int64_t table, const char* key, std::string* out)
{
	if (table < 4000000 || key == nullptr)
		return false;
	int64_t magic = 0;
	int64_t capacity = 0;
	int64_t entries = 0;
	if (!read_i64(reinterpret_cast<void*>(table), 0, &magic))
		return false;
	if (magic != kAilangHashMagic)
		return false;
	if (!read_i64(reinterpret_cast<void*>(table), 8, &capacity))
		return false;
	if (!read_i64(reinterpret_cast<void*>(table), 24, &entries))
		return false;
	if (capacity <= 0 || capacity > (1 << 20) || (capacity & (capacity - 1)) != 0)
		return false;
	if (entries < 4000000)
		return false;
	for (int64_t slot = 0; slot < capacity; slot++) {
		int64_t hash = 0;
		int64_t keyPtr = 0;
		int64_t value = 0;
		size_t base = static_cast<size_t>(slot) * 32;
		if (!read_i64(reinterpret_cast<void*>(entries), base, &hash))
			return false;
		if (hash == 0 || hash == -1)
			continue;
		if (!read_i64(reinterpret_cast<void*>(entries), base + 8, &keyPtr))
			return false;
		if (!read_i64(reinterpret_cast<void*>(entries), base + 16, &value))
			return false;
		if (keyPtr < 4000000)
			continue;
		if (strcmp(reinterpret_cast<const char*>(keyPtr), key) != 0)
			continue;
		if (out != nullptr && value >= 4000000)
			*out = reinterpret_cast<const char*>(value);
		return true;
	}
	return false;
}

// NUL-separated Haiku attribute names. false means the result was not an array.
static bool
attr_names_from_result(int64_t result, std::string* names)
{
	if (names == nullptr || result < 4000000)
		return false;
	int64_t magic = 0;
	int64_t count = 0;
	int64_t data = 0;
	if (!read_i64(reinterpret_cast<void*>(result), 0, &magic))
		return false;
	if (magic != kAilangArrayMagic)
		return false;
	if (!read_i64(reinterpret_cast<void*>(result), 16, &count))
		return false;
	if (!read_i64(reinterpret_cast<void*>(result), 24, &data))
		return false;
	if (count < 0 || count > 100000)
		return false;
	names->clear();
	if (count == 0)
		return true;
	if (data < 4000000)
		return false;
	for (int64_t row = 0; row < count; row++) {
		int64_t hash = 0;
		size_t off = static_cast<size_t>(row) * 8;
		if (!read_i64(reinterpret_cast<void*>(data), off, &hash))
			return false;
		std::string name;
		if (!hash_cstr(hash, "name", &name))
			continue;
		if (name.empty() || name.size() >= B_FILE_NAME_LENGTH)
			continue;
		if (names->size() + name.size() + 1 > kMaxAttributeListingLength) {
			errno = E2BIG;
			return false;
		}
		names->append(name);
		names->push_back('\0');
	}
	return true;
}

static status_t
vfs_list_names(int64_t fileId, std::string* names)
{
	if (gFileTreeAPI == nullptr || gFileTreeAPI->FileTree_ListAttrs == nullptr
		|| gFileTreeAPI->PG_DestroyResult == nullptr) {
		errno = EIO;
		return posix_status();
	}
	int64_t result = gFileTreeAPI->FileTree_ListAttrs(tl_vfs_conn, fileId);
	if (result == 0) {
		errno = EIO;
		return posix_status();
	}
	bool ok = attr_names_from_result(result, names);
	gFileTreeAPI->PG_DestroyResult(result);
	if (!ok) {
		if (errno != E2BIG)
			errno = EIO;
		return posix_status();
	}
	return B_OK;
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

static int
vfs_stat_raw(const Descriptor& descriptor, const char* name,
	int64_t* typeOut, int64_t* sizeOut)
{
	if (gFileTreeAPI == nullptr || gFileTreeAPI->FileTree_StatAttr == nullptr) {
		errno = EIO;
		return -1;
	}
	if (gFileTreeAPI->FileTree_StatAttr(tl_vfs_conn, descriptor.vfs_file_id,
			name, typeOut, sizeOut) != 0) {
		errno = ENOENT;
		return -1;
	}
	if (sizeOut != nullptr && *sizeOut < 0) {
		errno = EIO;
		return -1;
	}
	return 0;
}

static status_t
vfs_load(const Descriptor& descriptor, const char* name, uint32* type,
	std::vector<char>* bytes)
{
	int64_t typeCode = 0;
	int64_t size = 0;
	if (vfs_stat_raw(descriptor, name, &typeCode, &size) != 0)
		return posix_status();
	if (static_cast<uint64_t>(size) > kMaxAttributeLength) {
		errno = E2BIG;
		return posix_status();
	}
	bytes->assign(static_cast<size_t>(size), 0);
	if (size > 0) {
		if (gFileTreeAPI == nullptr || gFileTreeAPI->FileTree_GetAttr == nullptr) {
			errno = EIO;
			return posix_status();
		}
		int64_t got = gFileTreeAPI->FileTree_GetAttr(tl_vfs_conn,
			descriptor.vfs_file_id, name, bytes->data(), size, &typeCode);
		if (got < 0) {
			errno = EIO;
			return posix_status();
		}
		bytes->resize(static_cast<size_t>(got));
	}
	*type = static_cast<uint32>(typeCode);
	return B_OK;
}

static status_t
vfs_store(const Descriptor& descriptor, const char* name, uint32 type,
	const std::vector<char>& bytes)
{
	if (gFileTreeAPI == nullptr || gFileTreeAPI->FileTree_SetAttr == nullptr) {
		errno = EIO;
		return posix_status();
	}
	const char empty = 0;
	const void* data = bytes.empty() ? static_cast<const void*>(&empty) : bytes.data();
	int64_t rc = gFileTreeAPI->FileTree_SetAttr(tl_vfs_conn, descriptor.vfs_file_id,
		name, static_cast<int64_t>(type), data, static_cast<int64_t>(bytes.size()));
	if (rc != 0) {
		errno = EIO;
		return posix_status();
	}
	return B_OK;
}

static ssize_t
vfs_read_attr(const Descriptor& descriptor, const char* attribute, off_t pos,
	void* buffer, size_t readBytes)
{
	int64_t typeCode = 0;
	int64_t size = 0;
	if (vfs_stat_raw(descriptor, attribute, &typeCode, &size) != 0)
		return -1;
	if (static_cast<uint64_t>(pos) > static_cast<uint64_t>(size)) {
		errno = EINVAL;
		return -1;
	}
	size_t available = static_cast<size_t>(size - pos);
	size_t copy = available < readBytes ? available : readBytes;
	if (copy == 0)
		return 0;
	std::vector<char> payload;
	uint32 type = 0;
	if (vfs_load(descriptor, attribute, &type, &payload) != B_OK)
		return -1;
	if (static_cast<uint64_t>(pos) >= payload.size())
		return 0;
	size_t have = payload.size() - static_cast<size_t>(pos);
	if (copy > have)
		copy = have;
	memcpy(buffer, payload.data() + pos, copy);
	return static_cast<ssize_t>(copy);
}

static ssize_t
vfs_write_attr(const Descriptor& descriptor, const char* attribute, uint32 type,
	off_t pos, const void* buffer, size_t writeBytes)
{
	std::vector<char> payload;
	int64_t typeCode = 0;
	int64_t size = 0;
	if (vfs_stat_raw(descriptor, attribute, &typeCode, &size) == 0) {
		uint32 oldType = 0;
		if (vfs_load(descriptor, attribute, &oldType, &payload) != B_OK)
			return -1;
	} else if (errno != ENOENT) {
		return -1;
	}
	errno = 0;
	size_t end = static_cast<size_t>(pos) + writeBytes;
	if (payload.size() < end)
		payload.resize(end, 0);
	if (writeBytes > 0)
		memcpy(payload.data() + static_cast<size_t>(pos), buffer, writeBytes);
	if (vfs_store(descriptor, attribute, type, payload) != B_OK)
		return -1;
	return static_cast<ssize_t>(writeBytes);
}

static int
vfs_remove_attr(const Descriptor& descriptor, const char* attribute)
{
	int64_t typeCode = 0;
	int64_t size = 0;
	if (vfs_stat_raw(descriptor, attribute, &typeCode, &size) != 0)
		return -1;
	if (gFileTreeAPI == nullptr || gFileTreeAPI->FileTree_RemoveAttr == nullptr) {
		errno = EIO;
		return -1;
	}
	if (gFileTreeAPI->FileTree_RemoveAttr(tl_vfs_conn, descriptor.vfs_file_id,
			attribute) != 0) {
		errno = EIO;
		return -1;
	}
	return 0;
}

static int
vfs_stat_attr(const Descriptor& descriptor, const char* attribute,
	struct attr_info* attrInfo)
{
	int64_t typeCode = 0;
	int64_t size = 0;
	if (vfs_stat_raw(descriptor, attribute, &typeCode, &size) != 0)
		return -1;
	attrInfo->type = static_cast<uint32>(typeCode);
	attrInfo->size = static_cast<off_t>(size);
	return 0;
}

static std::string
vfs_join(const Descriptor& base, const char* path)
{
	if (path == nullptr || path[0] == '\0')
		return base.path;
	if (path[0] == '/')
		return normalize_path(path);
	if (base.path.empty())
		return std::string();
	if (base.path == "/")
		return normalize_path(std::string("/") + path);
	return normalize_path(base.path + "/" + path);
}

static int
open_vfs_attr_dir(const Descriptor& base, const char* path)
{
	int64_t fileId = base.vfs_file_id;
	std::string full = base.path;
	if (path != nullptr) {
		full = vfs_join(base, path);
		if (full.empty()) {
			errno = ENOENT;
			return posix_status();
		}
		if (gFileTreeAPI != nullptr && gFileTreeAPI->FileTree_Resolve != nullptr) {
			fileId = gFileTreeAPI->FileTree_Resolve(tl_vfs_conn, full.c_str());
		} else {
			errno = ENOENT;
			return posix_status();
		}
		if (fileId <= 0) {
			errno = ENOENT;
			return posix_status();
		}
	}
	int id = add_attr_dir(-1, full, base.dev, static_cast<ino_t>(fileId));
	if (id >= 0)
		set_descriptor_vfs_file(id, fileId);
	return id;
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
		if (vfs_live(descriptor)) {
			std::string names;
			status_t listed = vfs_list_names(descriptor.vfs_file_id, &names);
			if (listed != B_OK)
				return listed;
			descriptor.listing = std::move(names);
			descriptor.listing_plain = true;
		} else if (vfs_session_node(descriptor)) {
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

void
set_filetree_api(const struct FileTreeAPI* api, int64_t conn)
{
	gFileTreeAPI = api;
	tl_vfs_conn = conn;
}

void
set_filetree_session(int64_t conn)
{
	tl_vfs_conn = conn;
}

int64_t
get_filetree_session()
{
	return tl_vfs_conn;
}

const struct FileTreeAPI*
filetree_api()
{
	return gFileTreeAPI;
}

int64_t
filetree_conn()
{
	return get_filetree_session();
}

status_t
copy_file_attributes(int srcFd, int dstFd)
{
	auto src = lookup(srcFd);
	auto dst = lookup(dstFd);
	if (!src || !dst)
		return B_FILE_ERROR;
	if (src->vfs_file_id == 0 || dst->vfs_file_id == 0)
		return B_UNSUPPORTED;
	if (gFileTreeAPI != nullptr && tl_vfs_conn != 0
		&& gFileTreeAPI->FileTree_CopyAttrs != nullptr) {
		if (gFileTreeAPI->FileTree_CopyAttrs(tl_vfs_conn, src->vfs_file_id,
				dst->vfs_file_id) != 0) {
			errno = EIO;
			return posix_status();
		}
		return B_OK;
	}
	if (vfs_session_node(*src) && vfs_session_node(*dst))
		return vfs_session_copy_attrs(srcFd, dstFd);
	return B_UNSUPPORTED;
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
	if (kanso::fs::vfs_live(*descriptor)) {
		if (!kanso::fs::vfs_name_ok(attribute))
			return -1;
		return kanso::fs::vfs_read_attr(*descriptor, attribute, pos, buffer, readBytes);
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
	if (kanso::fs::vfs_live(*descriptor)) {
		if (!kanso::fs::vfs_name_ok(attribute))
			return -1;
		return kanso::fs::vfs_write_attr(*descriptor, attribute, type, pos,
			buffer, writeBytes);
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
	if (kanso::fs::vfs_live(*descriptor)) {
		if (!kanso::fs::vfs_name_ok(attribute))
			return -1;
		return kanso::fs::vfs_remove_attr(*descriptor, attribute);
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
	if (kanso::fs::vfs_live(*descriptor)) {
		if (!kanso::fs::vfs_name_ok(attribute))
			return -1;
		return kanso::fs::vfs_stat_attr(*descriptor, attribute, attrInfo);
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

	bool fromVfs = kanso::fs::vfs_live(*from);
	bool toVfs = kanso::fs::vfs_live(*to);
	bool fromSession = !fromVfs && kanso::fs::vfs_session_node(*from);
	bool toSession = !toVfs && kanso::fs::vfs_session_node(*to);
	if (fromVfs || toVfs || fromSession || toSession) {
		if (!kanso::fs::vfs_name_ok(fromName) || !kanso::fs::vfs_name_ok(toName))
			return kanso::fs::posix_status();
		uint32 type = 0;
		std::vector<char> bytes;
		status_t moved = B_OK;
		if (fromVfs) {
			moved = kanso::fs::vfs_load(*from, fromName, &type, &bytes);
		} else if (fromSession) {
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
		if (toVfs) {
			moved = kanso::fs::vfs_store(*to, toName, type, bytes);
		} else if (toSession) {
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
		if (fromVfs) {
			if (kanso::fs::vfs_remove_attr(*from, fromName) != 0)
				return kanso::fs::posix_status();
		} else if (fromSession) {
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
		if (base && kanso::fs::vfs_live(*base))
			return kanso::fs::open_vfs_attr_dir(*base, path);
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
