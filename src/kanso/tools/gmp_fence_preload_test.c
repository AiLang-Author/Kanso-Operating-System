/* Runs under LD_PRELOAD of the fence built with the same prefix.
 *
 * libxul does not define SetMediaPluginSandbox; it calls it. A copy
 * of the symbol in this file would be the one dlsym(RTLD_DEFAULT)
 * finds, and a direct call would never enter the preload. The shell
 * test builds two libraries instead: one that calls the symbol, and
 * one that is the real definition (what libmozsandbox provides). The
 * preload sits in front of the call and RTLD_NEXT reaches the real
 * one.
 *
 * On the host the profile directory is executable, so a later dlopen
 * of the original path succeeding does not prove the broker handoff.
 * The proof is that the fd the real definition got from open() is a
 * memfd:kanso-gmp, and that a dlopen before any broker open is mapped
 * from that memfd.
 *
 * A read-only open of the named plugin is the memfd even outside
 * SetMediaPluginSandbox. The GMP child preloads libmozsandbox ahead of
 * this library, so the real sandbox function is what calls open. A
 * write open still returns the home file.
 */

#define _GNU_SOURCE

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const char kPrefix[] = KANSO_GMP_FENCE_PREFIX;

static int g_fail;

static void
fail(const char* what)
{
	fprintf(stderr, "FAIL %s\n", what);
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
is_memfd(int fd)
{
	char proc[64];
	char link[80];
	ssize_t n;
	if (fd < 0)
		return 0;
	snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
	n = readlink(proc, link, sizeof(link) - 1);
	if (n < 0)
		return 0;
	link[n] = '\0';
	return strstr(link, "memfd:kanso-gmp") != NULL;
}

static int
maps_memfd(void)
{
	FILE* f = fopen("/proc/self/maps", "re");
	char line[512];
	int found = 0;
	if (f == NULL)
		return 0;
	while (fgets(line, sizeof(line), f) != NULL) {
		if (strstr(line, "memfd:kanso-gmp") != NULL)
			found = 1;
	}
	fclose(f);
	return found;
}

static int
marker_of(void* handle)
{
	int (*marker)(void) = dlsym(handle, "kanso_fence_marker");
	if (marker == NULL)
		return -1;
	return marker();
}

static void
child_main(const char* good, const char* linkpath, const char* textpath,
	const char* marker_path)
{
	void* handle;
	int fd;
	struct stat a, b;
	handle = dlopen(good, RTLD_NOW);
	check(handle != NULL, "dlopen plugin before sandbox");
	check(handle != NULL && marker_of(handle) == 7, "marker before sandbox");
	check(maps_memfd(), "plugin mapped from the memfd");
	if (handle != NULL)
		dlclose(handle);
	check(dlopen(linkpath, RTLD_NOW) == NULL, "symlink dlopen refused");
	check(dlopen(textpath, RTLD_NOW) == NULL, "text dlopen refused");
	handle = dlopen(marker_path, RTLD_NOW);
	check(handle != NULL && marker_of(handle) == 7, "passthrough dlopen");
	if (handle != NULL)
		dlclose(handle);
	check(dlopen("libm.so.6", RTLD_NOW) != NULL, "libm passthrough");
	fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	check(fd >= 0, "open /dev/null");
	if (fd >= 0)
		close(fd);
	fd = open(good, O_RDONLY | O_CLOEXEC);
	check(fd >= 0 && is_memfd(fd), "read-only open is the sealed memfd");
	if (fd >= 0 && fstat(fd, &a) == 0 && stat(good, &b) == 0)
		check(a.st_dev != b.st_dev || a.st_ino != b.st_ino,
			"read-only open is not the home inode");
	if (fd >= 0)
		close(fd);
	fd = open(good, O_WRONLY | O_CLOEXEC);
	check(fd >= 0 && !is_memfd(fd), "write open stays on the home file");
	if (fd >= 0 && fstat(fd, &a) == 0 && stat(good, &b) == 0)
		check(a.st_dev == b.st_dev && a.st_ino == b.st_ino,
			"write open is the home inode");
	if (fd >= 0)
		close(fd);
	_exit(g_fail ? 1 : 0);
}

int
main(int argc, char** argv)
{
	char good[4096];
	char linkpath[4096];
	char textpath[4096];
	char dir[4096];
	const char* marker;
	void* real;
	void* caller;
	void (*setmedia)(const char*);
	void (*set_skip)(int);
	int (*broker_fd)(void);
	struct stat home, broker;
	pid_t pid;
	int status = 1;
	int held;
	if (argc != 4) {
		fprintf(stderr, "usage: %s marker.so real.so caller.so\n", argv[0]);
		return 2;
	}
	marker = argv[1];
	/* Real definition first, then the caller, matching a process that
	 * already has libmozsandbox loaded when libxul calls across. */
	real = dlopen(argv[2], RTLD_NOW | RTLD_GLOBAL);
	caller = dlopen(argv[3], RTLD_NOW | RTLD_GLOBAL);
	if (real == NULL || caller == NULL) {
		fprintf(stderr, "FAIL dlopen helper: %s\n", dlerror());
		return 1;
	}
	setmedia = (void (*)(const char*))dlsym(caller, "kanso_call_setmedia");
	set_skip = (void (*)(int))dlsym(real, "kanso_test_skip");
	broker_fd = (int (*)(void))dlsym(real, "kanso_test_broker");
	if (setmedia == NULL || set_skip == NULL || broker_fd == NULL) {
		fprintf(stderr, "FAIL helper symbols: %s\n", dlerror());
		return 1;
	}
	if (snprintf(good, sizeof(good),
			"%s/prof.1/gmp-widevinecdm/4.10.3112.0/libwidevinecdm.so",
			kPrefix) >= (int)sizeof(good)
		|| snprintf(linkpath, sizeof(linkpath),
			"%s/prof.1/gmp-widevinecdm/link/libwidevinecdm.so",
			kPrefix) >= (int)sizeof(linkpath)
		|| snprintf(textpath, sizeof(textpath),
			"%s/prof.1/gmp-widevinecdm/text/libwidevinecdm.so",
			kPrefix) >= (int)sizeof(textpath))
		return 1;
	snprintf(dir, sizeof(dir), "%s/prof.1/gmp-widevinecdm/4.10.3112.0", kPrefix);
	if (mkdir_p(dir) != 0) {
		fail("mkdir");
		return 1;
	}
	snprintf(dir, sizeof(dir), "%s/prof.1/gmp-widevinecdm/link", kPrefix);
	if (mkdir_p(dir) != 0 || copy_file(marker, good) != 0) {
		fail("fixture");
		return 1;
	}
	{
		int t = open(textpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		/* textpath's directory may not exist yet. */
		if (t < 0) {
			snprintf(dir, sizeof(dir), "%s/prof.1/gmp-widevinecdm/text", kPrefix);
			if (mkdir_p(dir) != 0) {
				fail("text dir");
				return 1;
			}
			t = open(textpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		}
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

	pid = fork();
	if (pid < 0) {
		fail("fork");
		return 1;
	}
	if (pid == 0)
		child_main(good, linkpath, textpath, marker);
	if (waitpid(pid, &status, 0) != pid) {
		fail("wait");
		return 1;
	}
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "child");

	/* Sandbox returns without opening. dlopen must still use a memfd,
	 * which is visible in maps, rather than the home path. */
	set_skip(1);
	setmedia(good);
	check(broker_fd() == -3, "sandbox skipped open");
	{
		void* handle = dlopen(good, RTLD_NOW);
		check(handle != NULL && marker_of(handle) == 7, "dlopen without broker");
		check(maps_memfd(), "mapped from memfd when the broker did not open");
		if (handle != NULL)
			dlclose(handle);
	}

	set_skip(0);
	setmedia(good);
	held = broker_fd();
	check(held >= 0 && is_memfd(held), "broker fd is the sealed memfd");
	if (held >= 0 && fstat(held, &broker) == 0 && stat(good, &home) == 0)
		check(broker.st_dev != home.st_dev || broker.st_ino != home.st_ino,
			"broker fd is not the home inode");
	/* glibc open_verify reads the broker fd and does not seek. A second
	 * open that reads the snapshot must not move that fd. */
	check(held >= 0 && lseek(held, 0, SEEK_CUR) == 0, "broker fd starts at 0");
	{
		int fd = open(good, O_RDONLY | O_CLOEXEC);
		char magic[4];
		ssize_t n = -1;
		check(fd >= 0 && is_memfd(fd), "later read-only open stays on the memfd");
		if (fd >= 0)
			n = read(fd, magic, sizeof(magic));
		check(n == 4 && memcmp(magic, "\177ELF", 4) == 0,
			"later open reads the ELF header");
		if (fd >= 0) {
			check(lseek(fd, 0, SEEK_END) >= 0, "later open can reach the end");
			close(fd);
		}
		check(held >= 0 && lseek(held, 0, SEEK_CUR) == 0,
			"reading another open leaves the broker fd at 0");
		if (held >= 0) {
			n = read(held, magic, sizeof(magic));
			check(n == 4 && memcmp(magic, "\177ELF", 4) == 0,
				"broker fd reads ELF without a seek");
		}
	}
	if (held >= 0)
		close(held);

	setmedia(textpath);
	check(broker_fd() < 0, "refused plugin is not opened");

	if (g_fail || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return 1;
	printf("gmp fence preload ok\n");
	return 0;
}
