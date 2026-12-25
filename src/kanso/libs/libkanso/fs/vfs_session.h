// Document files live in FileTree. Ported apps reach them through the
// abstract socket \0kanso/filetree, which PID 1 serves as the session
// user named in /run/kanso/session-user. This is not a kernel mount.
//
// Only /users, /shared, and /sandboxes (and their children) take this
// path. Every other path stays a kernel fd and user.kanso xattrs.
// /data/sandboxes is the host jail directory, not the /sandboxes tree.
//
// The filetree volume stays unregistered: its mount point is "/" and
// registering it would claim every absolute path. Document nodes use
// makedev(0, 253). A simple attribute query on a host volume also asks
// this socket when the session file names a user, and those hits use
// device 253. Compound queries stay on the host walk. Disk decryption
// and the pgcrypto unwrap are not this path; they run before Init opens
// the role connection.
//
// One connection per request. One socket read or write moves at most
// 1 MiB, and WRITE replaces the whole blob. A document under /users or
// /shared whose size or range passes that cap is read and written on a
// blob fd from OPENFD. /sandboxes stays on the socket and returns EFBIG
// past the cap. A document open fails with EIO when the socket is down
// and does not create a host node.
#ifndef KANSO_FS_VFS_SESSION_H
#define KANSO_FS_VFS_SESSION_H

#include "fs/descriptors.h"
#include "fs/query_scan.h"

#include <sys/types.h>
#include <sys/sysmacros.h>

#include <stdint.h>

#include <string>
#include <vector>

#include <dirent.h>

#include <SupportDefs.h>
#include <fs_attr.h>

struct stat;

namespace kanso {
namespace fs {

constexpr int64_t kVfsIoCap = 1048576;
// Kanso's open flag for "the link itself, not what it points at".
constexpr int kVfsNoTraverse = 0x2000;

inline dev_t
vfs_node_dev()
{
	return makedev(0, 253);
}

inline bool
vfs_session_node(const Descriptor& descriptor)
{
	return descriptor.vfs_file_id != 0 && descriptor.linux_fd < 0;
}

bool vfs_document_path(const std::string& path);
// path with every symbolic link FileTree holds in it taken, the last one
// too when followLast: a FileTree path free of links (the last component
// may be a link when followLast is false, or missing), or the kernel path
// a link leads out to. B_LINK_LIMIT past 40 links. Paths outside FileTree
// come back normalized.
status_t vfs_route(const std::string& path, bool followLast,
	std::string* routed);
status_t vfs_read_link(const std::string& path, char* buffer,
	size_t* bufferSize);
status_t vfs_read_link_node(const Descriptor& descriptor, char* buffer,
	size_t* bufferSize);
status_t vfs_create_symlink(const std::string& path, const std::string& target);

// QUERY op attr value. Hits use vfs_node_dev, and the parent path is
// cached so an entry_ref opens without a volume. On failure hits is
// empty. The caller keeps its host walk.
status_t vfs_collect_document_query(const std::string& op,
	const std::string& attr, const std::string& value,
	std::vector<QueryHit>* hits);

int vfs_open_document(const std::string& path, int openMode, bool knownDir);

ssize_t vfs_positioned_io(Descriptor& descriptor, off_t pos, bool write,
	void* buffer, size_t size);

// Sends CLOSED when a blob fd was written, then closes it. close_fd
// calls this. A second call is a no-op.
void vfs_release_document(Descriptor& descriptor);

// Maps a document whose size or range passes kVfsIoCap. The mapping is
// the blob itself. offset is a page multiple. The caller munmaps it.
status_t vfs_map_document(Descriptor& descriptor, off_t offset, size_t length,
	bool write, void** address);

ssize_t vfs_read_directory(Descriptor& descriptor, struct dirent* buffer,
	size_t bufferSize, uint32 maxCount);

off_t vfs_seek(Descriptor& descriptor, off_t pos, int seekType);

status_t vfs_stat_node(const Descriptor& descriptor, struct stat* stat);

status_t vfs_stat_path(const std::string& path, struct stat* stat);

status_t vfs_write_stat_node(Descriptor& descriptor, const struct stat* stat,
	int statMask);

status_t vfs_write_stat_path(const std::string& path, const struct stat* stat,
	int statMask);

status_t vfs_mkdir(const std::string& path);

// directory true is rmdir. false is unlink.
status_t vfs_unlink(const std::string& path, bool directory);

status_t vfs_rename(const std::string& from, const std::string& to);

// One entry of a document folder, as the server lists it to this account.
struct VfsEntry {
	int64_t id = 0;
	bool is_dir = false;
	std::string name;
};

// The entries of the document folder at path. The server checks the
// listing as any other LIST.
status_t vfs_list_path(const std::string& path, std::vector<VfsEntry>* out);

// FileTree's change counter: socket changes plus kernel view changes.
// false when the counter page cannot be read.
bool vfs_change_count(uint64_t* count);

ssize_t vfs_session_read_attr(const Descriptor& descriptor, const char* name,
	off_t pos, void* buffer, size_t size);

ssize_t vfs_session_write_attr(const Descriptor& descriptor, const char* name,
	uint32 type, off_t pos, const void* buffer, size_t size);

int vfs_session_remove_attr(const Descriptor& descriptor, const char* name);

int vfs_session_stat_attr(const Descriptor& descriptor, const char* name,
	struct attr_info* info);

status_t vfs_session_list_attr_names(int64_t fileId, std::string* names);

int vfs_session_open_attr_dir(const Descriptor& descriptor);

int vfs_session_open_attr_path(const std::string& path);

status_t vfs_session_copy_attrs(int srcFd, int dstFd);

status_t vfs_session_load_attr(const Descriptor& descriptor, const char* name,
	uint32* type, std::vector<char>* bytes);

status_t vfs_session_store_attr(const Descriptor& descriptor, const char* name,
	uint32 type, const std::vector<char>& bytes);

}  // namespace fs
}  // namespace kanso

#endif  // KANSO_FS_VFS_SESSION_H
