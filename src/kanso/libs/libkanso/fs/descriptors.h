// Process-wide table of Kanso file descriptors.
// Files and directories use the real Linux fd (so fcntl(F_SETFD) in the kits
// hits the right description). Symlink (O_NOTRAVERSE) and attribute-directory
// descriptors use a virtual fd that is not a kernel fd.
// Lookup returns a shared_ptr: close unpublishes the id, and an in-flight
// call keeps the Linux fd open until it drops the pointer.
#ifndef KANSO_FS_DESCRIPTORS_H
#define KANSO_FS_DESCRIPTORS_H

#include <sys/types.h>
#include <stdint.h>

#include <memory>
#include <mutex>
#include <string>

#include <SupportDefs.h>

struct dirent;

namespace kanso {
namespace fs {

struct QueryCursor;

enum class Kind {
	File,
	Dir,
	Symlink,
	AttrDir,
	Query
};

struct Descriptor {
	Kind kind = Kind::File;
	int public_fd = -1;
	int linux_fd = -1;
	int file_fd = -1;
	std::string path;
	dev_t dev = 0;
	ino_t ino = 0;
	// Non-zero when this descriptor is a PG file. 0 means a host file.
	int64_t vfs_file_id = 0;
	// Blob fd from OPENFD. -1 until a read or write passes the socket cap.
	// blob_dirty means close must tell FileTree to fstat the blob.
	int blob_fd = -1;
	bool blob_writable = false;
	bool blob_dirty = false;
	std::mutex pos_lock;
	off_t pos = 0;

	// Attribute directory listing (Kind::AttrDir).
	// listing_plain: names are already Haiku names (VFS). Otherwise they
	// are NUL-separated mangled xattr names.
	std::string listing;
	size_t listing_index = 0;
	bool listing_valid = false;
	bool listing_plain = false;
	std::mutex attr_lock;

	// Volume query (Kind::Query). The cursor walks on read.
	std::shared_ptr<QueryCursor> query;

	~Descriptor();
};

std::shared_ptr<Descriptor> lookup(int fd);

// Takes ownership of linux_fd on success. On failure the caller still owns it.
int adopt_fd(Kind kind, int linux_fd, const std::string& path, dev_t dev, ino_t ino);

int add_symlink(const std::string& path, dev_t dev, ino_t ino);

int add_attr_dir(int file_fd, const std::string& path, dev_t dev, ino_t ino);

// Marks a descriptor opened through FileTree. 0 clears it.
void set_descriptor_vfs_file(int fd, int64_t file_id);
int64_t descriptor_vfs_file(int fd);

// VFS node: file or directory backed by PG, with no kernel fd.
int add_vfs_node(Kind kind, const std::string& path, dev_t dev, int64_t file_id);

int add_query(std::shared_ptr<QueryCursor> cursor, const std::string& path,
	dev_t dev);

status_t close_fd(int fd);

int dup_descriptor(int fd);

// After _kern_rename, keep stored paths pointed at the new location.
void retarget_descriptor_paths(const std::string& from, const std::string& to);

// Attribute directory listing. Defined in fs_attr.cpp.
ssize_t read_attr_dir(Descriptor& descriptor, struct dirent* buffer,
	size_t bufferSize, uint32 maxCount);

}  // namespace fs
}  // namespace kanso

#endif  // KANSO_FS_DESCRIPTORS_H
