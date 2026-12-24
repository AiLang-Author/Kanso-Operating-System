/* Direct tests of the seal. This binary is not the preload: its own
 * open() must stay libc, or the walk would recurse. The prefix is
 * compiled in. There is no environment override.
 *
 * argv: marker.so pie-binary
 */

#define _GNU_SOURCE

#include "gmp_fence.h"

#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif
#ifndef F_SEAL_EXEC
#define F_SEAL_EXEC 0x0020
#endif

static const char kPrefix[] = KANSO_GMP_FENCE_PREFIX;
static int g_fail;

static void
fail(const char* what)
{
	fprintf(stderr, "FAIL %s: %s\n", what, strerror(errno));
	g_fail = 1;
}

static void
check(int cond, const char* what)
{
	if (!cond)
		fail(what);
}

static int
mkdir_p(const char* path)
{
	char buf[4096];
	size_t n = strlen(path);
	size_t i;
	if (n == 0 || n >= sizeof(buf))
		return -1;
	memcpy(buf, path, n + 1);
	for (i = 1; i < n; i++) {
		if (buf[i] != '/')
			continue;
		buf[i] = '\0';
		if (mkdir(buf, 0755) != 0 && errno != EEXIST)
			return -1;
		buf[i] = '/';
	}
	if (mkdir(buf, 0755) != 0 && errno != EEXIST)
		return -1;
	return 0;
}

static int
copy_file(const char* src, const char* dst)
{
	char buf[8192];
	int in = open(src, O_RDONLY | O_CLOEXEC);
	int out;
	if (in < 0)
		return -1;
	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (out < 0) {
		close(in);
		return -1;
	}
	for (;;) {
		ssize_t n = read(in, buf, sizeof(buf));
		char* p;
		ssize_t left;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(in);
			close(out);
			return -1;
		}
		if (n == 0)
			break;
		p = buf;
		left = n;
		while (left > 0) {
			ssize_t w = write(out, p, (size_t)left);
			if (w < 0) {
				if (errno == EINTR)
					continue;
				close(in);
				close(out);
				return -1;
			}
			p += w;
			left -= w;
		}
	}
	close(in);
	return close(out);
}

static int
join(char* out, size_t cap, const char* a, const char* b, const char* c,
	const char* d, const char* e)
{
	int n = snprintf(out, cap, "%s/%s/%s/%s/%s", a, b, c, d, e);
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return 0;
}

static int
parent_dir(char* out, size_t cap, const char* path)
{
	const char* slash = strrchr(path, '/');
	size_t n;
	if (slash == NULL || slash == path)
		return -1;
	n = (size_t)(slash - path);
	if (n >= cap)
		return -1;
	memcpy(out, path, n);
	out[n] = '\0';
	return 0;
}

static int
is_memfd(int fd)
{
	char proc[64];
	char link[64];
	ssize_t n;
	snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
	n = readlink(proc, link, sizeof(link) - 1);
	if (n < 0)
		return 0;
	link[n] = '\0';
	return strstr(link, "memfd:kanso-gmp") != NULL;
}

static void
expect_err(const char* path, int want, const char* what)
{
	int fd = kanso_gmp_fence_seal(path);
	int err = errno;
	if (fd >= 0) {
		fprintf(stderr, "FAIL %s: sealed a path that should be refused\n", what);
		close(fd);
		g_fail = 1;
		return;
	}
	if (err != want) {
		fprintf(stderr, "FAIL %s: errno %d (%s), want %d\n", what, err,
			strerror(err), want);
		g_fail = 1;
	}
}

static void
check_plugin(const char* path, const char* what)
{
	struct stat st;
	unsigned want = F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL
		| F_SEAL_EXEC;
	int seals;
	void* map;
	void* handle;
	int (*marker)(void);
	char via[64];
	unsigned char magic[4];
	int fd = kanso_gmp_fence_seal(path);
	if (fd < 0) {
		fail(what);
		return;
	}
	check(is_memfd(fd), "memfd name");
	if (fstat(fd, &st) != 0) {
		fail("fstat memfd");
		close(fd);
		return;
	}
	seals = fcntl(fd, F_GET_SEALS);
	check(seals >= 0 && ((unsigned)seals & want) == want, "seals");
	errno = 0;
	check(write(fd, "x", 1) < 0, "sealed against write");
	map = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
	check(map != MAP_FAILED, "mmap PROT_EXEC");
	if (map != MAP_FAILED) {
		check(memcmp(map, ELFMAG, SELFMAG) == 0, "elf magic");
		munmap(map, (size_t)st.st_size);
	}
	snprintf(via, sizeof(via), "/proc/self/fd/%d", fd);
	handle = dlopen(via, RTLD_NOW);
	check(handle != NULL, "dlopen memfd");
	if (handle != NULL) {
		marker = dlsym(handle, "kanso_fence_marker");
		check(marker != NULL && marker() == 7, "marker");
		dlclose(handle);
	}
	/* Snapshot: rewriting the home file does not change the memfd. */
	{
		int home = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
		check(home >= 0, "home stays writable");
		if (home >= 0) {
			ssize_t w = write(home, "nope", 4);
			check(w == 4, "overwrite home");
			close(home);
		}
	}
	check(pread(fd, magic, sizeof(magic), 0) == 4, "pread memfd");
	check(memcmp(magic, ELFMAG, sizeof(magic)) == 0, "snapshot kept the elf");
	close(fd);
}

int
main(int argc, char** argv)
{
	char wide[4096];
	char openh[4096];
	char dir[4096];
	char linkpath[4096];
	char midpath[4096];
	char textpath[4096];
	char piepath[4096];
	char bigpath[4096];
	char climb[4096];
	char extra[4096];
	char dotprof[4096];
	char mismatch[4096];
	const char* marker;
	const char* pie;
	int big;
	if (argc != 3) {
		fprintf(stderr, "usage: %s marker.so pie\n", argv[0]);
		return 2;
	}
	marker = argv[1];
	pie = argv[2];
	if (kPrefix[0] != '/') {
		fprintf(stderr, "FAIL prefix is not absolute\n");
		return 1;
	}
	if (join(wide, sizeof(wide), kPrefix, "prof.1", "gmp-widevinecdm",
			"4.10.3112.0", "libwidevinecdm.so") != 0
		|| join(openh, sizeof(openh), kPrefix, "prof.1", "gmp-gmpopenh264",
			"2.7.0", "libgmpopenh264.so") != 0
		|| join(linkpath, sizeof(linkpath), kPrefix, "prof.1", "gmp-widevinecdm",
			"link", "libwidevinecdm.so") != 0
		|| join(midpath, sizeof(midpath), kPrefix, "linked", "gmp-widevinecdm",
			"4.10.3112.0", "libwidevinecdm.so") != 0
		|| join(textpath, sizeof(textpath), kPrefix, "prof.1", "gmp-widevinecdm",
			"text", "libwidevinecdm.so") != 0
		|| join(piepath, sizeof(piepath), kPrefix, "prof.1", "gmp-widevinecdm",
			"pie", "libwidevinecdm.so") != 0
		|| join(bigpath, sizeof(bigpath), kPrefix, "prof.1", "gmp-widevinecdm",
			"big", "libwidevinecdm.so") != 0
		|| join(mismatch, sizeof(mismatch), kPrefix, "prof.1", "gmp-widevinecdm",
			"9", "libgmpopenh264.so") != 0
		|| join(dotprof, sizeof(dotprof), kPrefix, ".hidden", "gmp-widevinecdm",
			"1", "libwidevinecdm.so") != 0)
		return 1;
	if (parent_dir(dir, sizeof(dir), wide) != 0 || mkdir_p(dir) != 0
		|| parent_dir(dir, sizeof(dir), openh) != 0 || mkdir_p(dir) != 0
		|| parent_dir(dir, sizeof(dir), linkpath) != 0 || mkdir_p(dir) != 0
		|| parent_dir(dir, sizeof(dir), textpath) != 0 || mkdir_p(dir) != 0
		|| parent_dir(dir, sizeof(dir), piepath) != 0 || mkdir_p(dir) != 0
		|| parent_dir(dir, sizeof(dir), bigpath) != 0 || mkdir_p(dir) != 0
		|| parent_dir(dir, sizeof(dir), mismatch) != 0 || mkdir_p(dir) != 0) {
		fail("mkdir");
		return 1;
	}
	if (copy_file(marker, wide) != 0 || copy_file(marker, openh) != 0
		|| copy_file(marker, mismatch) != 0 || copy_file(pie, piepath) != 0) {
		fail("copy");
		return 1;
	}
	{
		int t = open(textpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		if (t < 0 || write(t, "hello\n", 6) != 6) {
			fail("text fixture");
			return 1;
		}
		close(t);
	}
	unlink(linkpath);
	if (symlink(marker, linkpath) != 0) {
		fail("symlink");
		return 1;
	}
	snprintf(dir, sizeof(dir), "%s/linked", kPrefix);
	unlink(dir);
	if (symlink("prof.1", dir) != 0) {
		fail("middle symlink");
		return 1;
	}

	check(kanso_gmp_fence_matches(wide), "widevine shape");
	check(kanso_gmp_fence_matches(openh), "openh264 shape");
	check(!kanso_gmp_fence_matches(mismatch), "kind and soname stay paired");
	check(!kanso_gmp_fence_matches("/tmp/libwidevinecdm.so"), "outside prefix");
	check(!kanso_gmp_fence_matches(dotprof), "dot profile");

	check_plugin(wide, "widevine seal");
	/* check_plugin rewrote wide. Restore it for nothing else; openh is intact. */
	check_plugin(openh, "openh264 seal");

	expect_err(linkpath, ELOOP, "final symlink");
	expect_err(midpath, ELOOP, "middle symlink");
	expect_err(textpath, ENOEXEC, "text file");
	expect_err(piepath, ENOEXEC, "pie with an interpreter");
	expect_err(mismatch, ENOENT, "wrong soname");
	expect_err("/tmp/libwidevinecdm.so", ENOENT, "outside");
	expect_err(dotprof, ENOENT, "dot profile seal");

	if (snprintf(climb, sizeof(climb),
			"%s/prof.1/../prof.1/gmp-widevinecdm/4.10.3112.0/libwidevinecdm.so",
			kPrefix) >= (int)sizeof(climb))
		return 1;
	expect_err(climb, ENOENT, "dotdot");
	{
		size_t n = strlen(openh);
		if (n + sizeof("/extra") > sizeof(extra))
			return 1;
		memcpy(extra, openh, n);
		memcpy(extra + n, "/extra", sizeof("/extra"));
	}
	expect_err(extra, ENOENT, "extra component");

	big = open(bigpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (big < 0 || ftruncate(big, (off_t)KANSO_GMP_FENCE_MAX + 1) != 0) {
		fail("big fixture");
		return 1;
	}
	close(big);
	expect_err(bigpath, EFBIG, "oversize");
	unlink(bigpath);

	if (g_fail)
		return 1;
	printf("gmp fence seal ok\n");
	return 0;
}
