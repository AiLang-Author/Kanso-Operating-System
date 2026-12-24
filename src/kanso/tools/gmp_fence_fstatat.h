#ifndef KANSO_GMP_FENCE_FSTATAT_H
#define KANSO_GMP_FENCE_FSTATAT_H

#include <stdint.h>

struct seccomp_data;

/* newfstatat in the GMP sandbox.
 *
 * glibc stat() is syscall 262. The GMP policy traps that and, with no
 * file broker, answers it as an unknown syscall. Widevine then dies
 * the way Mozilla bug 1912328 describes.
 *
 * The answer is an fstat of a descriptor this process already holds.
 * The path string is compared and never handed to the kernel, so a
 * relative path, a directory fd, or ".." cannot walk off the list.
 * Anything that is not on the list fails closed.
 *
 * The list is the files SetMediaPluginSandbox has already opened, plus
 * the fenced plugin memfd. Paths it records only so the open can fail
 * (/proc/self/maps, /proc/stat, /proc/net/unix, the cgroup probes) are
 * not on it.
 */

/* Remember an fd this process already opened. Does not close fd.
 * The path has to be absolute. Returns 0, or -1 if it is refused. */
int kanso_gmp_fstatat_hold(const char* path, int fd);

/* Open the fixed GMP allow-list and hold those fds. Missing files stay
 * off the list. The GMP startup sweep closes fds it did not open itself,
 * so a descriptor held here dies unless a later open of the same path
 * replaces it. */
void kanso_gmp_fstatat_open_fixed(void);

/* 1 if path is one of the files SetMediaPluginSandbox opens. */
int kanso_gmp_fstatat_fixed(const char* path);

/* Hold an fd for every regular file this process already has mapped.
 * Called once, just before the GMP seccomp filter is installed, after
 * the startup sweep has closed every other descriptor. A later stat is
 * still an fstat of one of these fds. A path that is not mapped is not
 * opened. /proc (other than the two files the sandbox itself opens),
 * cgroup paths, and passwd stay closed even if a mapping names them.
 * The kernel records one path (/lib/libc.so.6). Widevine stats the
 * soname in another directory (/lib64/libc.so.6) when that name is the
 * same inode. That second string is held too. A different inode is not. */
void kanso_gmp_fstatat_hold_mapped(void);

/* Point the loaded libmozsandbox GMP policy at the trap. 0 if this
 * process now has the isolated newfstatat, -1 if libmozsandbox is
 * absent or is not the build this was checked against. A mismatch
 * leaves the policy untouched. */
int kanso_gmp_fstatat_arm(void);

intptr_t kanso_gmp_newfstatat_trap(const struct seccomp_data* args, void* aux);

#endif
