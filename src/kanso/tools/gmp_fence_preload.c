/* System plugin fence. jaild preloads it for programs on its client
 * list. The browser is not patched. A program is not added by a
 * catalog flag.
 *
 * Firefox's GMP child puts libmozsandbox.so in front of this library
 * on LD_PRELOAD and keeps the previous value in MOZ_ORIG_LD_PRELOAD.
 * libmozsandbox defines SetMediaPluginSandbox, so the child calls the
 * real function. It does not define open or dlopen, so those still
 * reach here. The parent process does not prepend that library, and
 * there this definition of SetMediaPluginSandbox runs too.
 *
 * The real function runs outside seccomp and open()s the plugin once
 * (Dup::NO). The broker later steals that fd from the open trap.
 * glibc's loader reads that fd and does not seek. A dup shares the
 * snapshot's offset, which is the end of the file after the copy, so
 * the read returns nothing and dlopen reports "file too short". Each
 * read-only open is a new file description of the sealed memfd, at
 * offset 0. The path string the broker stores stays the profile path,
 * which is the path dlopen uses. The broker takes one fd. The copy
 * kept here is not that fd.
 * Write opens are passed through, so a download can replace the file.
 * The snapshot already handed out stays sealed.
 *
 * The sandbox function sometimes returns without opening (the feature
 * bit is off, or MOZ_DISABLE_GMP_SANDBOX). g_handed is set only when
 * an open was actually diverted, which is the only proof the broker
 * holds the memfd. Otherwise dlopen seals again and maps /proc/self/fd
 * of that memfd. /proc may be noexec; the mapping is the memfd, not
 * the proc mount. A matching path that fails the checks does not fall
 * through to the home file.
 */

#define _GNU_SOURCE

#include "gmp_fence.h"
#include "gmp_fence_fstatat.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

static int (*real_open)(const char*, int, ...);
static void* (*real_dlopen)(const char*, int);
static void (*real_setmedia)(const char*);

static int g_memfd = -1;
static int g_handed;
static char g_path[4096];
static __thread int g_took;
static __thread int g_resolving;
static __thread int g_sealing;

/* libxul and libnspr look up dlsym@GLIBC_2.34. The CDM looks up
 * dlsym@GLIBC_2.2.5. Both versions are this function. resolve() must
 * not call it: the fence's own reference would bind to itself. */
static void* (*real_dlsym_fn)(void*, const char*);

static void*
next_dlsym(void* handle, const char* symbol)
{
	if (real_dlsym_fn == NULL) {
		real_dlsym_fn = (void* (*)(void*, const char*))dlvsym(
			RTLD_NEXT, "dlsym", "GLIBC_2.34");
	}
	if (real_dlsym_fn == NULL)
		return NULL;
	return real_dlsym_fn(handle, symbol);
}

static void
resolve(void)
{
	if (g_resolving)
		return;
	g_resolving = 1;
	if (real_open == NULL)
		real_open = next_dlsym(RTLD_NEXT, "open");
	if (real_dlopen == NULL)
		real_dlopen = next_dlsym(RTLD_NEXT, "dlopen");
	if (real_setmedia == NULL)
		real_setmedia = next_dlsym(RTLD_NEXT,
			"_ZN7mozilla21SetMediaPluginSandboxEPKc");
	g_resolving = 0;
}

static int
same_path(const char* path)
{
	return path != NULL && g_path[0] != '\0' && strcmp(path, g_path) == 0;
}

/* One line, so a GMP child that dies in Load still says which path and
 * which step failed. stderr is the jail log. */
static void
note(const char* what, const char* path, int err)
{
	char line[640];
	int n;
	if (path == NULL)
		path = "(null)";
	n = snprintf(line, sizeof(line), "kanso-gmp-fence: %s errno=%d %s\n",
		what, err, path);
	if (n > 0) {
		size_t w = (size_t)n;
		if (w >= sizeof(line))
			w = sizeof(line) - 1;
		(void)!write(STDERR_FILENO, line, w);
	}
}

static void
note_dl(const char* what, const char* path, int err)
{
	const char* msg = dlerror();
	char line[768];
	int n;
	if (path == NULL)
		path = "(null)";
	if (msg == NULL)
		msg = "";
	n = snprintf(line, sizeof(line), "kanso-gmp-fence: %s errno=%d %s %s\n",
		what, err, path, msg);
	if (n > 0) {
		size_t w = (size_t)n;
		if (w >= sizeof(line))
			w = sizeof(line) - 1;
		(void)!write(STDERR_FILENO, line, w);
	}
}

static int
pluginish(const char* path)
{
	if (path == NULL)
		return 0;
	return strstr(path, "widevine") != NULL || strstr(path, "openh264") != NULL
		|| strstr(path, "gmp-") != NULL || strstr(path, "libgmp") != NULL;
}

static int remember(const char* path, int fd);

/* Plain read of a named plugin. O_PATH looks like O_RDONLY in
 * O_ACCMODE, and a create or truncate must still hit the home file. */
static int
read_only_open(int flags)
{
	if ((flags & O_ACCMODE) != O_RDONLY)
		return 0;
	if ((flags & (O_DIRECTORY | O_CREAT | O_TRUNC | O_EXCL | O_APPEND)) != 0)
		return 0;
#ifdef O_PATH
	if ((flags & O_PATH) != 0)
		return 0;
#endif
	return 1;
}

/* New open file description at offset 0. A dup shares one offset, and
 * glibc reads the broker fd without seeking. /proc/self/fd is rejected
 * once the GMP filter is installed. That case dups the snapshot. The
 * dup shares the snapshot's offset, not the offset of a description
 * already returned to the broker. */
static int
reopen_memfd(const char* path, int memfd, int flags)
{
	char via[64];
	int oflags = O_RDONLY;
	int fd;
	int err;
	if ((flags & O_CLOEXEC) != 0)
		oflags |= O_CLOEXEC;
	if ((size_t)snprintf(via, sizeof(via), "/proc/self/fd/%d", memfd)
		>= sizeof(via)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = (int)syscall(SYS_openat, AT_FDCWD, via, oflags, 0);
	if (fd >= 0)
		return fd;
	err = errno;
	note("reopen", path, err);
	fd = fcntl(memfd, F_DUPFD_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if ((flags & O_CLOEXEC) == 0 && fcntl(fd, F_SETFD, 0) != 0) {
		err = errno;
		close(fd);
		errno = err;
		return -1;
	}
	return fd;
}

static int
hand_memfd(const char* path, int flags)
{
	int fd;
	int sealed;
	if (g_memfd < 0 || !same_path(path)) {
		g_sealing = 1;
		sealed = kanso_gmp_fence_seal(path);
		g_sealing = 0;
		if (sealed < 0 || !remember(path, sealed)) {
			int err = sealed < 0 ? errno : EACCES;
			note("seal", path, err);
			errno = err;
			return -1;
		}
	}
	fd = reopen_memfd(path, g_memfd, flags);
	if (fd < 0)
		return -1;
	g_took = 1;
	g_handed = 1;
	note("handed", path, fd);
	return fd;
}

/* Until the patch lands, every open tries again. A two-try cap was
 * inherited across fork by the GMP child, which then installed the
 * filter from the unpatched policy. arm() itself returns once it has
 * landed. */
static void
arm_fstatat(void)
{
	(void)kanso_gmp_fstatat_arm();
}

__attribute__((constructor))
static void
fence_start(void)
{
	arm_fstatat();
}

/* The GMP filter is installed from inside libmozsandbox, which does not
 * define these, so this definition is the one it calls. Snapshot the
 * mappings first. The startup sweep has already closed every fd it does
 * not own.
 *
 * The forward path is the syscall instruction. Calling libc from here
 * would bind back to this definition. glibc's wrappers return -1 and
 * set errno; the kernel returns a negative errno. */
#ifndef PR_SET_SECCOMP
#define PR_SET_SECCOMP 22
#endif
#ifndef SECCOMP_MODE_FILTER
#define SECCOMP_MODE_FILTER 2
#endif
#ifndef __NR_seccomp
#define __NR_seccomp 317
#endif
#ifndef __NR_prctl
#define __NR_prctl 157
#endif
#ifndef SECCOMP_SET_MODE_FILTER
#define SECCOMP_SET_MODE_FILTER 1
#endif

static long
raw_syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6)
{
	long ret;
	register long r10 __asm__("r10") = a4;
	register long r8 __asm__("r8") = a5;
	register long r9 __asm__("r9") = a6;
	__asm__ volatile("syscall"
		: "=a"(ret)
		: "a"(number), "D"(a1), "S"(a2), "d"(a3),
		  "r"(r10), "r"(r8), "r"(r9)
		: "rcx", "r11", "memory");
	return ret;
}

/* The CDM imports syscall(), not kill() or exit(). A self-kill that
 * way has to be logged before the instruction, because exit_group
 * does not return. libc kill() from the parent does not pass here. */
static void
note_fatal_syscall(long number, long a1, long a2, long a3)
{
	char path[160];
	snprintf(path, sizeof(path),
		"num=%ld a1=%ld a2=%ld a3=%ld self=%d ppid=%d",
		number, a1, a2, a3, (int)getpid(), (int)getppid());
	note("fatal-syscall", path, 0);
}

static int
fatal_syscall(long number)
{
	return number == __NR_kill || number == __NR_tkill || number == __NR_tgkill
		|| number == __NR_exit || number == __NR_exit_group;
}

static long
forward_syscall(long number, long a1, long a2, long a3, long a4, long a5,
	long a6)
{
	long ret;
	if ((number == __NR_seccomp && a1 == SECCOMP_SET_MODE_FILTER)
		|| (number == __NR_prctl && a1 == PR_SET_SECCOMP
			&& a2 == SECCOMP_MODE_FILTER))
		kanso_gmp_fstatat_hold_mapped();
	if (fatal_syscall(number))
		note_fatal_syscall(number, a1, a2, a3);
	ret = raw_syscall(number, a1, a2, a3, a4, a5, a6);
	if (ret < 0 && ret >= -4095) {
		errno = (int)-ret;
		return -1;
	}
	return ret;
}

EXPORT int
prctl(int option, unsigned long arg2, unsigned long arg3, unsigned long arg4,
	unsigned long arg5)
{
	long ret;
	if (option == PR_SET_SECCOMP && arg2 == SECCOMP_MODE_FILTER)
		kanso_gmp_fstatat_hold_mapped();
	ret = raw_syscall(__NR_prctl, (long)option, (long)arg2, (long)arg3,
		(long)arg4, (long)arg5, 0);
	if (ret < 0 && ret >= -4095) {
		errno = (int)-ret;
		return -1;
	}
	return (int)ret;
}

EXPORT long
syscall(long number, ...)
{
	va_list ap;
	long a1;
	long a2;
	long a3;
	long a4;
	long a5;
	long a6;
	va_start(ap, number);
	a1 = va_arg(ap, long);
	a2 = va_arg(ap, long);
	a3 = va_arg(ap, long);
	a4 = va_arg(ap, long);
	a5 = va_arg(ap, long);
	a6 = va_arg(ap, long);
	va_end(ap);
	return forward_syscall(number, a1, a2, a3, a4, a5, a6);
}

static int
fence_open(const char* path, int flags, mode_t mode)
{
	arm_fstatat();
	if (!g_sealing && !g_resolving && pluginish(path)
		&& (!read_only_open(flags) || !kanso_gmp_fence_matches(path)))
		note(read_only_open(flags) ? "open skip" : "open write", path, flags);
	if (!g_sealing && !g_resolving && read_only_open(flags)
		&& kanso_gmp_fence_matches(path)) {
		return hand_memfd(path, flags);
	}
	if (real_open == NULL && !g_resolving)
		resolve();
	{
		int opened;
		if (real_open != NULL)
			opened = real_open(path, flags, mode);
		else
			opened = (int)syscall(SYS_openat, AT_FDCWD, path, flags,
				(int)mode);
		/* The sandbox keeps this descriptor and closes any other copy
		 * opened earlier. Stat has to fstat the one it kept. */
		if (opened >= 0 && read_only_open(flags)
			&& kanso_gmp_fstatat_fixed(path))
			(void)kanso_gmp_fstatat_hold(path, opened);
		return opened;
	}
}

#define DEFINE_OPEN(name)                                          \
	EXPORT int name(const char* path, int flags, ...)              \
	{                                                              \
		mode_t mode = 0;                                           \
		if ((flags & O_CREAT) != 0) {                              \
			va_list ap;                                            \
			va_start(ap, flags);                                   \
			mode = (mode_t)va_arg(ap, int);                        \
			va_end(ap);                                            \
		}                                                          \
		return fence_open(path, flags, mode);                      \
	}

DEFINE_OPEN(open)
DEFINE_OPEN(open64)

/* fd may be -1. The path is recorded either way, so a refused plugin
 * is not opened from the home during the sandbox call. */
static int
remember(const char* path, int fd)
{
	size_t n;
	if (path == NULL)
		return 0;
	n = strlen(path);
	if (n == 0 || n >= sizeof(g_path)) {
		if (fd >= 0)
			close(fd);
		return 0;
	}
	/* Hold the snapshot before dropping the previous fd, so a stat
	 * in between cannot fstat a closed descriptor. */
	if (fd >= 0 && kanso_gmp_fstatat_hold(path, fd) != 0)
		note("fstatat hold", path, EACCES);
	if (g_memfd >= 0 && g_memfd != fd)
		close(g_memfd);
	memcpy(g_path, path, n + 1);
	g_memfd = fd;
	return 1;
}

EXPORT void
_ZN7mozilla21SetMediaPluginSandboxEPKc(const char* path)
{
	int sealed = -1;
	resolve();
	if (kanso_gmp_fence_matches(path)) {
		g_sealing = 1;
		sealed = kanso_gmp_fence_seal(path);
		g_sealing = 0;
		if (!remember(path, sealed)) {
			static const char longpath[] = "kanso-gmp-fence: path\n";
			(void)!write(STDERR_FILENO, longpath, sizeof(longpath) - 1);
			return;
		}
		/* The open inside the real function is what proves the broker
		 * kept the dup. A skipped open must not count. */
		g_took = 0;
	}
	if (real_setmedia != NULL)
		real_setmedia(path);
	else {
		static const char missing[] = "kanso-gmp-fence: sandbox entry missing\n";
		(void)!write(STDERR_FILENO, missing, sizeof(missing) - 1);
	}
	/* The broker holds the memfd only if its open went through us.
	 * A refused plugin in this call must not leave an older handoff
	 * pointing at a path we no longer stored. */
	if (real_setmedia != NULL && g_took && g_memfd >= 0 && same_path(path))
		g_handed = 1;
	else if (kanso_gmp_fence_matches(path))
		g_handed = 0;
}

EXPORT void*
dlopen(const char* path, int flags)
{
	int fd;
	char via[64];
	void* handle;
	resolve();
	if (real_dlopen == NULL) {
		errno = ENOSYS;
		return NULL;
	}
	if (!kanso_gmp_fence_matches(path)) {
		void* skipped;
		if (!pluginish(path))
			return real_dlopen(path, flags);
		note("dlopen skip", path, 0);
		skipped = real_dlopen(path, flags);
		if (skipped == NULL)
			note_dl("dlopen skip fail", path, errno);
		return skipped;
	}
	/* The GMP sandbox already holds the memfd under this path. If the
	 * loader still cannot map it, try the snapshot fd directly and
	 * leave both results in the log. */
	if (g_handed && same_path(path) && g_memfd >= 0) {
		handle = real_dlopen(path, flags);
		if (handle != NULL) {
			note("dlopen broker", path, 0);
			return handle;
		}
		note_dl("dlopen broker fail", path, errno);
		if ((size_t)snprintf(via, sizeof(via), "/proc/self/fd/%d", g_memfd)
			>= sizeof(via)) {
			errno = ENAMETOOLONG;
			note("dlopen memfd", path, errno);
			return NULL;
		}
		handle = real_dlopen(via, flags);
		if (handle == NULL)
			note_dl("dlopen memfd fail", via, errno);
		else
			note("dlopen memfd", via, g_memfd);
		return handle;
	}
	fd = kanso_gmp_fence_seal(path);
	if (fd < 0) {
		note("dlopen seal", path, errno);
		return NULL;
	}
	if ((size_t)snprintf(via, sizeof(via), "/proc/self/fd/%d", fd) >= sizeof(via)) {
		close(fd);
		errno = ENAMETOOLONG;
		return NULL;
	}
	handle = real_dlopen(via, flags);
	close(fd);
	if (handle == NULL)
		note_dl("dlopen fresh fail", via, errno);
	else
		note("dlopen fresh", path, fd);
	return handle;
}

/* Google's library CDM contract, as this .so's manifest declares it:
 * module 4, interface 10, host 10 and 11. The binary exports only
 * InitializeCdmModule_4, DeinitializeCdmModule, CreateCdmInstance,
 * GetCdmVersion, and VerifyCdmHost_0. Firefox calls the first three
 * after dlopen. VerifyCdmHost_0 is not in this Iceweasel. A null
 * CreateCdmInstance is the spec's failure, and it does not show up as
 * a sandbox violation. */
static void
log_cdm(const char* text)
{
	char line[160];
	int n;
	if (text == NULL)
		return;
	n = snprintf(line, sizeof(line), "kanso-gmp-fence: cdm %s\n", text);
	if (n > 0) {
		size_t w = (size_t)n;
		if (w >= sizeof(line))
			w = sizeof(line) - 1;
		(void)!write(STDERR_FILENO, line, w);
	}
}

static void (*real_cdm_init)(void);
static void (*real_cdm_deinit)(void);
static void* (*real_get_host)(int, void*);

static void
cdm_init_wrap(void)
{
	log_cdm("InitializeCdmModule_4 enter");
	if (real_cdm_init != NULL)
		real_cdm_init();
	log_cdm("InitializeCdmModule_4 return");
}

static void
cdm_deinit_wrap(void)
{
	log_cdm("DeinitializeCdmModule enter");
	if (real_cdm_deinit != NULL)
		real_cdm_deinit();
	log_cdm("DeinitializeCdmModule return");
}

static void*
cdm_get_host(int version, void* user)
{
	void* host = NULL;
	char line[80];
	if (real_get_host != NULL)
		host = real_get_host(version, user);
	snprintf(line, sizeof(line), "GetCdmHost ver=%d host=%p", version, host);
	log_cdm(line);
	return host;
}

typedef void* (*create_fn)(int, const char*, uint32_t, void* (*)(int, void*),
	void*);
static create_fn real_create;

static void*
cdm_create_wrap(int version, const char* key, uint32_t key_len,
	void* (*get_host)(int, void*), void* user)
{
	char key_buf[64];
	char line[140];
	void* cdm;
	uint32_t n;
	if (key == NULL)
		key_len = 0;
	n = key_len;
	if (n >= sizeof(key_buf))
		n = sizeof(key_buf) - 1;
	if (n > 0)
		memcpy(key_buf, key, n);
	key_buf[n] = '\0';
	real_get_host = get_host;
	snprintf(line, sizeof(line), "CreateCdmInstance ver=%d key=%s enter",
		version, n > 0 ? key_buf : "(empty)");
	log_cdm(line);
	cdm = NULL;
	if (real_create != NULL)
		cdm = real_create(version, key, key_len, cdm_get_host, user);
	snprintf(line, sizeof(line), "CreateCdmInstance ver=%d result=%p",
		version, cdm);
	log_cdm(line);
	return cdm;
}

typedef int (*verify_fn)(const void*, uint32_t);
static verify_fn real_verify;

static int
cdm_verify_wrap(const void* files, uint32_t count)
{
	char line[80];
	int ok = 0;
	if (real_verify != NULL)
		ok = real_verify(files, count);
	snprintf(line, sizeof(line), "VerifyCdmHost_0 files=%u result=%d",
		count, ok);
	log_cdm(line);
	return ok;
}

static void*
cdm_wrap(const char* symbol, void* found)
{
	if (found == NULL || symbol == NULL)
		return found;
	if (strcmp(symbol, "InitializeCdmModule_4") == 0) {
		real_cdm_init = (void (*)(void))found;
		log_cdm("lookup InitializeCdmModule_4");
		return (void*)cdm_init_wrap;
	}
	if (strcmp(symbol, "DeinitializeCdmModule") == 0) {
		real_cdm_deinit = (void (*)(void))found;
		log_cdm("lookup DeinitializeCdmModule");
		return (void*)cdm_deinit_wrap;
	}
	if (strcmp(symbol, "CreateCdmInstance") == 0) {
		real_create = (create_fn)found;
		log_cdm("lookup CreateCdmInstance");
		return (void*)cdm_create_wrap;
	}
	if (strcmp(symbol, "VerifyCdmHost_0") == 0) {
		real_verify = (verify_fn)found;
		log_cdm("lookup VerifyCdmHost_0");
		return (void*)cdm_verify_wrap;
	}
	if (strcmp(symbol, "GetCdmVersion") == 0)
		log_cdm("lookup GetCdmVersion");
	return found;
}

/* Defined below. libmozsandbox looks this name up through dlsym and
 * stores the pointer, so the GMP child never calls the versioned
 * export directly. */
int kanso_sigaction(int, const struct sigaction*, struct sigaction*);

static void*
cdm_dlsym(void* handle, const char* symbol)
{
	void* found;
	/* libmozsandbox is in front of this library in the GMP child and
	 * resolves sigaction with dlsym(RTLD_DEFAULT). That pointer is
	 * what the child actually calls. Return the observer so SIGTERM
	 * is logged before nsAppShell's handler runs. */
	if (symbol != NULL && strcmp(symbol, "sigaction") == 0)
		return (void*)kanso_sigaction;
	found = next_dlsym(handle, symbol);
	return cdm_wrap(symbol, found);
}

/* libxul uses dlsym@GLIBC_2.34. The CDM uses dlsym@GLIBC_2.2.5.
 * One unversioned export reaches neither of those lookups. */
__attribute__((visibility("default"))) void*
kanso_dlsym_old(void* handle, const char* symbol)
{
	return cdm_dlsym(handle, symbol);
}

__attribute__((visibility("default"))) void*
kanso_dlsym_new(void* handle, const char* symbol)
{
	return cdm_dlsym(handle, symbol);
}

__asm__(".symver kanso_dlsym_old, dlsym@GLIBC_2.2.5");
__asm__(".symver kanso_dlsym_new, dlsym@@GLIBC_2.34");

/* nsAppShell installs the SIGTERM handler that writes GQIT. Wrapping
 * that handler is what records si_pid. The log write is the only work
 * done in the handler; snprintf is not async-signal-safe. */
static struct sigaction g_term_next;

static void
append_span(char* buf, int* used, int cap, const char* text)
{
	while (*text != '\0' && *used < cap)
		buf[(*used)++] = *text++;
}

static void
append_signed(char* buf, int* used, int cap, int value)
{
	char tmp[16];
	unsigned int mag;
	int n = 0;
	if (value < 0) {
		append_span(buf, used, cap, "-");
		mag = (unsigned int)(-(value + 1)) + 1u;
	} else {
		mag = (unsigned int)value;
	}
	do {
		tmp[n++] = (char)('0' + (mag % 10u));
		mag /= 10u;
	} while (mag != 0 && n < (int)sizeof(tmp));
	while (n > 0 && *used < cap)
		buf[(*used)++] = tmp[--n];
}

static void
note_term(int sig, siginfo_t* info)
{
	char buf[192];
	int used = 0;
	int code = info != NULL ? info->si_code : 0;
	int pid = info != NULL ? (int)info->si_pid : 0;
	int uid = info != NULL ? (int)info->si_uid : 0;
	append_span(buf, &used, (int)sizeof(buf) - 1, "kanso-gmp-fence: sig sig=");
	append_signed(buf, &used, (int)sizeof(buf) - 1, sig);
	append_span(buf, &used, (int)sizeof(buf) - 1, " code=");
	append_signed(buf, &used, (int)sizeof(buf) - 1, code);
	append_span(buf, &used, (int)sizeof(buf) - 1, " pid=");
	append_signed(buf, &used, (int)sizeof(buf) - 1, pid);
	append_span(buf, &used, (int)sizeof(buf) - 1, " uid=");
	append_signed(buf, &used, (int)sizeof(buf) - 1, uid);
	append_span(buf, &used, (int)sizeof(buf) - 1, " self=");
	append_signed(buf, &used, (int)sizeof(buf) - 1, (int)getpid());
	append_span(buf, &used, (int)sizeof(buf) - 1, " ppid=");
	append_signed(buf, &used, (int)sizeof(buf) - 1, (int)getppid());
	append_span(buf, &used, (int)sizeof(buf) - 1, "\n");
	if (used > 0)
		(void)!write(STDERR_FILENO, buf, (size_t)used);
}

static void
term_observe(int sig, siginfo_t* info, void* context)
{
	note_term(sig, info);
	if ((g_term_next.sa_flags & SA_SIGINFO) != 0) {
		if (g_term_next.sa_sigaction != NULL)
			g_term_next.sa_sigaction(sig, info, context);
		return;
	}
	if (g_term_next.sa_handler != SIG_DFL && g_term_next.sa_handler != SIG_IGN
		&& g_term_next.sa_handler != NULL)
		g_term_next.sa_handler(sig);
}

/* libc exports one sigaction, at GLIBC_2.2.5. A plain definition would
 * not carry that version. */
__attribute__((visibility("default"))) int
kanso_sigaction(int sig, const struct sigaction* act, struct sigaction* old)
{
	static int (*real_sigaction)(int, const struct sigaction*,
		struct sigaction*);
	struct sigaction wrapped;
	if (real_sigaction == NULL) {
		real_sigaction = (int (*)(int, const struct sigaction*,
			struct sigaction*))dlvsym(RTLD_NEXT, "sigaction",
			"GLIBC_2.2.5");
	}
	if (real_sigaction == NULL) {
		errno = ENOSYS;
		return -1;
	}
	if (sig != SIGTERM || act == NULL || act->sa_handler == SIG_DFL
		|| act->sa_handler == SIG_IGN)
		return real_sigaction(sig, act, old);
	g_term_next = *act;
	wrapped = *act;
	wrapped.sa_flags |= SA_SIGINFO;
	wrapped.sa_sigaction = term_observe;
	return real_sigaction(sig, &wrapped, old);
}

__asm__(".symver kanso_sigaction, sigaction@@GLIBC_2.2.5");
