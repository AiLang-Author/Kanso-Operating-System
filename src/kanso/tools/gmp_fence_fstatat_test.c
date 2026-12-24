/* Host checks for the isolated GMP newfstatat.
 *
 * The first child installs its own trap and proves a path the table
 * does not hold is never stated, including through a directory fd.
 * The second child loads Iceweasel's libmozsandbox with the fence in
 * front of the real GMP policy and checks the same boundary there.
 */
#define _GNU_SOURCE

#include "gmp_fence_fstatat.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <link.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static void
on_sigsys(int sig, siginfo_t* info, void* ctx)
{
	ucontext_t* uc = ctx;
	greg_t* reg = uc->uc_mcontext.gregs;
	struct seccomp_data data;
	(void)sig;
	memset(&data, 0, sizeof(data));
	if (info->si_syscall != __NR_newfstatat) {
		reg[REG_RAX] = -ENOSYS;
		return;
	}
	data.nr = __NR_newfstatat;
	data.args[0] = (uint64_t)reg[REG_RDI];
	data.args[1] = (uint64_t)reg[REG_RSI];
	data.args[2] = (uint64_t)reg[REG_RDX];
	data.args[3] = (uint64_t)reg[REG_R10];
	reg[REG_RAX] = kanso_gmp_newfstatat_trap(&data, NULL);
}

static int
install_trap_filter(void)
{
	struct sock_filter filt[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
			offsetof(struct seccomp_data, arch)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
			offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_newfstatat, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog = {
		.len = (unsigned short)(sizeof(filt) / sizeof(filt[0])),
		.filter = filt,
	};
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_sigsys;
	sa.sa_flags = SA_SIGINFO;
	if (sigaction(SIGSYS, &sa, NULL) != 0)
		return -1;
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
		return -1;
	if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) != 0)
		return -1;
	return 0;
}

static int
do_stat(const char* path, struct stat* st)
{
	return (int)syscall(SYS_newfstatat, AT_FDCWD, path, st, 0);
}

/* Child: only the fd we held can be stated. */
static int
trap_child(void)
{
	char dir[] = "/tmp/gmp-fstatat-XXXXXX";
	char file[128];
	char link[128];
	char slip[128];
	int fd;
	int dirfd;
	struct stat st;
	struct stat bare;
	char libc_maps[256];
	char libc_alias[256];
	struct stat libc_before;
	libc_maps[0] = '\0';
	libc_alias[0] = '\0';
	memset(&libc_before, 0, sizeof(libc_before));
	if (mkdtemp(dir) == NULL)
		return 2;
	snprintf(file, sizeof(file), "%s/data", dir);
	snprintf(link, sizeof(link), "%s/link", dir);
	snprintf(slip, sizeof(slip), "%s/data/../../etc/passwd", dir);
	fd = open(file, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0 || write(fd, "abcdef", 6) != 6)
		return 3;
	if (kanso_gmp_fstatat_hold(file, fd) != 0)
		return 4;
	if (symlink("/etc/passwd", link) != 0)
		return 5;
	dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd < 0)
		return 6;
	if (fstat(fd, &bare) != 0)
		return 7;
	/* Libraries already mapped may be stated. Nothing else may.
	 * Record the lib64 name before the trap, while stat is still the kernel. */
	{
		FILE* maps = fopen("/proc/self/maps", "re");
		char row[512];
		while (maps != NULL && fgets(row, sizeof(row), maps) != NULL) {
			char* mark = strstr(row, " /");
			if (mark != NULL && strstr(mark, "libc.so") != NULL) {
				sscanf(mark + 1, "%255s", libc_maps);
				break;
			}
		}
		if (maps != NULL)
			fclose(maps);
		if (libc_maps[0] != '\0') {
			const char* other = strcmp(libc_maps, "/lib64/libc.so.6") == 0
				? "/lib/libc.so.6" : "/lib64/libc.so.6";
			struct stat mapped;
			struct stat alias;
			if (strcmp(libc_maps, other) != 0 && stat(libc_maps, &mapped) == 0
				&& stat(other, &alias) == 0
				&& mapped.st_dev == alias.st_dev
				&& mapped.st_ino == alias.st_ino) {
				snprintf(libc_alias, sizeof(libc_alias), "%s", other);
				libc_before = alias;
			}
		}
	}
	kanso_gmp_fstatat_hold_mapped();
	if (install_trap_filter() != 0)
		return 8;

	memset(&st, 0, sizeof(st));
	if (do_stat(file, &st) != 0 || st.st_size != 6 || st.st_ino != bare.st_ino)
		return 10;
	if (stat(file, &st) != 0 || st.st_size != 6)
		return 11;
	errno = 0;
	if (do_stat("/etc/passwd", &st) != -1 || errno != ENOENT)
		return 12;
	{
		FILE* maps = fopen("/proc/self/maps", "re");
		char row[512];
		char libc[256];
		libc[0] = '\0';
		while (maps != NULL && fgets(row, sizeof(row), maps) != NULL) {
			char* mark = strstr(row, " /");
			if (mark != NULL && strstr(mark, "libc.so") != NULL) {
				sscanf(mark + 1, "%255s", libc);
				break;
			}
		}
		if (maps != NULL)
			fclose(maps);
		if (libc[0] == '\0' || do_stat(libc, &st) != 0 || st.st_ino == 0)
			return 26;
		if (libc_alias[0] != '\0') {
			struct stat alias;
			memset(&alias, 0, sizeof(alias));
			if (do_stat(libc_alias, &alias) != 0
				|| alias.st_ino != libc_before.st_ino)
				return 27;
		}
	}
	errno = 0;
	if (do_stat("/proc/self/maps", &st) != -1 || errno != ENOENT)
		return 13;
	errno = 0;
	if (do_stat("/proc/self/mem", &st) != -1 || errno != ENOENT)
		return 14;
	errno = 0;
	if (do_stat("/proc/1/status", &st) != -1 || errno != ENOENT)
		return 15;
	errno = 0;
	if (do_stat(link, &st) != -1 || errno != ENOENT)
		return 16;
	errno = 0;
	if (do_stat(slip, &st) != -1 || errno != ENOENT)
		return 17;
	/* A longer name that only starts with the held path is not a match. */
	{
		char extra[160];
		snprintf(extra, sizeof(extra), "%sX", file);
		errno = 0;
		if (do_stat(extra, &st) != -1 || errno != ENOENT)
			return 23;
		snprintf(extra, sizeof(extra), "%s/", file);
		errno = 0;
		if (do_stat(extra, &st) != -1 || errno != ENOENT)
			return 24;
	}
	errno = 0;
	if (do_stat("data", &st) != -1 || errno != ENOENT)
		return 18;
	errno = 0;
	if (syscall(SYS_newfstatat, dirfd, "data", &st, 0) != -1 || errno != ENOENT)
		return 19;
	errno = 0;
	if (syscall(SYS_newfstatat, AT_FDCWD, file, &st, 0x4000) != -1
		|| errno != EINVAL)
		return 20;
	memset(&st, 0, sizeof(st));
	if (syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH) != 0
		|| st.st_size != 6 || st.st_ino != bare.st_ino)
		return 21;
	/* An absolute path still has to match. A directory fd does not
	 * widen it, and a different absolute path stays denied. */
	errno = 0;
	if (syscall(SYS_newfstatat, dirfd, "/etc/passwd", &st, 0) != -1
		|| errno != ENOENT)
		return 22;
	close(fd);
	close(dirfd);
	unlink(file);
	unlink(link);
	rmdir(dir);
	return 0;
}

struct find_base {
	uintptr_t base;
};

static int
find_moz(struct dl_phdr_info* info, size_t size, void* data)
{
	struct find_base* hit = data;
	const char* name = info->dlpi_name;
	size_t n;
	(void)size;
	if (name == NULL)
		return 0;
	n = strlen(name);
	if (n >= 16 && strcmp(name + n - 16, "libmozsandbox.so") == 0) {
		hit->base = info->dlpi_addr;
		return 1;
	}
	return 0;
}

/* Child started with libmozsandbox and the fence already loaded. */
static int
gmp_child(void)
{
	struct find_base hit;
	int devnull;
	int etc;
	int kept;
	void (*set_media)(const char*);
	struct stat st;
	struct stat before;
	unsigned char jump[2];
	char libc_path[256];
	char libc_alias[256];
	struct stat libc_before;

	memset(&hit, 0, sizeof(hit));
	libc_path[0] = '\0';
	libc_alias[0] = '\0';
	memset(&libc_before, 0, sizeof(libc_before));
	{
		FILE* maps = fopen("/proc/self/maps", "re");
		char row[512];
		while (maps != NULL && fgets(row, sizeof(row), maps) != NULL) {
			char* mark = strstr(row, " /");
			if (mark != NULL && strstr(mark, "libc.so") != NULL) {
				sscanf(mark + 1, "%255s", libc_path);
				break;
			}
		}
		if (maps != NULL)
			fclose(maps);
	}
	if (libc_path[0] != '\0') {
		const char* other = strcmp(libc_path, "/lib64/libc.so.6") == 0
			? "/lib/libc.so.6" : "/lib64/libc.so.6";
		struct stat mapped;
		struct stat alias;
		if (strcmp(libc_path, other) != 0 && stat(libc_path, &mapped) == 0
			&& stat(other, &alias) == 0
			&& mapped.st_dev == alias.st_dev && mapped.st_ino == alias.st_ino) {
			snprintf(libc_alias, sizeof(libc_alias), "%s", other);
			libc_before = alias;
		}
	}
	dl_iterate_phdr(find_moz, &hit);
	if (hit.base == 0)
		return 30;
	devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
	etc = open("/etc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	kept = open("/dev/null", O_RDONLY | O_CLOEXEC);
	if (devnull < 0 || etc < 0 || kept < 0)
		return 31;
	if (stat("/proc/cpuinfo", &before) != 0)
		return 32;
	/* Consumed by SetMediaPluginSandbox. Any live fd keeps it from
	 * aborting before the filter exists. */
	*(int*)(hit.base + 0x39458) = devnull;
	/* The fence also exports this name. Bind the copy inside libmozsandbox. */
	{
		void* moz = dlopen("/usr/lib/iceweasel/libmozsandbox.so",
			RTLD_NOLOAD | RTLD_NOW);
		set_media = moz == NULL ? NULL : dlsym(moz,
			"_ZN7mozilla21SetMediaPluginSandboxEPKc");
	}
	if (set_media == NULL)
		return 33;
	set_media("/proc/cpuinfo");

	memset(&st, 0, sizeof(st));
	if (stat("/proc/cpuinfo", &st) != 0 || st.st_ino != before.st_ino)
		return 40;
	errno = 0;
	if (stat("/etc/passwd", &st) != -1 || errno != ENOENT)
		return 41;
	errno = 0;
	if (stat("/proc/self/maps", &st) != -1 || errno != ENOENT)
		return 42;
	errno = 0;
	if (stat("/proc/self/mem", &st) != -1 || errno != ENOENT)
		return 43;
	errno = 0;
	if (stat("/proc/1/maps", &st) != -1 || errno != ENOENT)
		return 44;
	errno = 0;
	if (stat("/sys/fs/cgroup", &st) != -1 || errno != ENOENT)
		return 45;
	errno = 0;
	if (syscall(SYS_newfstatat, etc, "passwd", &st, 0) != -1 || errno != ENOENT)
		return 46;
	errno = 0;
	if (stat("cpuinfo", &st) != -1 || errno != ENOENT)
		return 47;
	errno = 0;
	if (stat("/proc/cpuinfo/", &st) != -1 || errno != ENOENT)
		return 50;
	errno = 0;
	if (stat("/proc/cpuinfo/../self/mem", &st) != -1 || errno != ENOENT)
		return 51;
	errno = 0;
	if (stat("/proc//cpuinfo", &st) != -1 || errno != ENOENT)
		return 52;
	if (syscall(SYS_newfstatat, kept, "", &st, AT_EMPTY_PATH) != 0)
		return 48;
	/* The bytes the policy was patched to. */
	jump[0] = *(unsigned char*)(hit.base + 0x2c7f0);
	jump[1] = *(unsigned char*)(hit.base + 0x2c7f1);
	if (jump[0] != 0x48 || jump[1] != 0xb8)
		return 49;
	/* libc_path was recorded before the filter. The filter install is
	 * what holds it. A miss here means the snapshot never ran. */
	if (libc_path[0] == '\0' || stat(libc_path, &st) != 0 || st.st_ino == 0)
		return 53;
	if (libc_alias[0] != '\0'
		&& (stat(libc_alias, &st) != 0 || st.st_ino != libc_before.st_ino))
		return 54;
	return 0;
}

static int
run_child(int (*fn)(void))
{
	pid_t pid = fork();
	int status;
	if (pid < 0)
		return -1;
	if (pid == 0)
		_exit(fn());
	if (waitpid(pid, &status, 0) < 0)
		return -1;
	if (WIFSIGNALED(status)) {
		fprintf(stderr, "FAIL child signal %d\n", WTERMSIG(status));
		return -1;
	}
	if (!WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

int
main(int argc, char** argv)
{
	int rc;
	pid_t pid;
	int status;
	if (argc > 1 && strcmp(argv[1], "--gmp") == 0)
		return gmp_child();

	rc = run_child(trap_child);
	if (rc != 0) {
		fprintf(stderr, "FAIL trap child %d\n", rc);
		return 1;
	}
	fprintf(stderr, "trap child ok\n");

	if (argc < 2) {
		fprintf(stderr, "usage: %s fence.so\n", argv[0]);
		return 2;
	}
	pid = fork();
	if (pid < 0)
		return 1;
	if (pid == 0) {
		char preload[1024];
		snprintf(preload, sizeof(preload),
			"/usr/lib/iceweasel/libmozsandbox.so:%s", argv[1]);
		setenv("LD_PRELOAD", preload, 1);
		setenv("LD_LIBRARY_PATH", "/usr/lib/iceweasel", 1);
		execl(argv[0], argv[0], "--gmp", (char*)NULL);
		_exit(127);
	}
	if (waitpid(pid, &status, 0) < 0)
		return 1;
	if (WIFSIGNALED(status)) {
		fprintf(stderr, "FAIL gmp child signal %d\n", WTERMSIG(status));
		return 1;
	}
	rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	if (rc != 0) {
		fprintf(stderr, "FAIL gmp child %d\n", rc);
		return 1;
	}
	fprintf(stderr, "gmp child ok\n");
	return 0;
}
