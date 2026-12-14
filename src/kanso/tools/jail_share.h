// A folder shown inside a jail: a detached copy of its mount, cloned in
// the host mount namespace and attached in the jail's own namespace.
// A bind of a host-namespace path made from the jail's namespace is
// EINVAL, which is why the copy is taken before the jail namespace exists.
#pragma once

#include <sys/types.h>

namespace kanso::jail {

// Clones the mount of the folder at path (relative to dirfd), without
// following a final symlink and without the mounts below it. The copy is
// no-exec, no-setuid and no-devices, and read-only when readonly is set.
// Returns the descriptor, or -1 with errno set. EACCES when the folder
// is not a directory owned by owner.
int OpenShare(int dirfd, const char* path, uid_t owner, bool readonly);

// Places the copy at target, an existing directory of the calling
// process's mount namespace. Returns 0, or -1 with errno set.
int AttachShare(int fd, const char* target);

}  // namespace kanso::jail
