/* Isolated newfstatat for the Firefox GMP sandbox.
 *
 * The policy change lives here, not in the jail's syscall list. The
 * jail already allows newfstatat. libmozsandbox's GMP policy traps it
 * and rejects the path. Patching that policy in memory keeps the
 * kernel from ever walking a path the plugin names: the trap fstats an
 * fd opened before the filter, and only when the path bytes match.
 */

#define _GNU_SOURCE

#include "gmp_fence_fstatat.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <link.h>
#include <linux/seccomp.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef AT_SYMLINK_NOFOLLOW
#define AT_SYMLINK_NOFOLLOW 0x100
#endif
#ifndef AT_NO_AUTOMOUNT
#define AT_NO_AUTOMOUNT 0x800
#endif
#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif

#define PATH_CAP 256
#define SLOT_CAP 160

/* libmozsandbox.so build f1b94d23148d84ec9afa96632aa77c144c063a00.
 * GMPSandboxPolicy::EvaluateSyscall, the tail that only special-cases
 * readlinkat (267) and openat (257) and otherwise falls into the
 * common policy. That fall-through is what denies newfstatat (262). */
static const unsigned char k_build_id[20] = {
	0xf1, 0xb9, 0x4d, 0x23, 0x14, 0x8d, 0x84, 0xec, 0x9a, 0xfa,
	0x96, 0x63, 0x2a, 0xa7, 0x7c, 0x14, 0x4c, 0x06, 0x3a, 0x00
};
static const unsigned char k_site[20] = {
	0x81, 0xfa, 0x0b, 0x01, 0x00, 0x00, 0x74, 0x55,
	0x81, 0xfa, 0x01, 0x01, 0x00, 0x00,
	0x0f, 0x85, 0xcb, 0x04, 0x00, 0x00
};

enum {
	k_build_id_off = 0x280,
	k_site_off = 0x2c7f0,
	k_openat_off = 0x2c804,
	k_readlink_off = 0x2c84d,
	k_store_off = 0x2c840,
	k_default_off = 0x2cccf,
	k_new_off = 0x36020,
	k_vt_counted = 0x37ac0,
	k_vt_trap = 0x37b38
};

/* Files SetMediaPluginSandbox actually opens. The Error entries are
 * omitted on purpose: those opens are meant to fail, and stat of them
 * must fail too. */
static const char* const k_fixed[] = {
	"/dev/urandom",
	"/dev/random",
	"/etc/ld.so.cache",
	"/sys/devices/system/cpu/cpu0/tsc_freq_khz",
	"/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq",
	"/proc/cpuinfo",
	"/proc/sys/crypto/fips_enabled",
};

int
kanso_gmp_fstatat_fixed(const char* path)
{
	size_t i;
	if (path == NULL)
		return 0;
	for (i = 0; i < sizeof(k_fixed) / sizeof(k_fixed[0]); i++) {
		if (strcmp(path, k_fixed[i]) == 0)
			return 1;
	}
	return 0;
}

/* Signal-safe. A few denials are enough to see which path the CDM used. */
static void
log_deny(const char* why, const char* path)
{
	static atomic_int budget = 48;
	char buf[240];
	size_t n = 0;
	const char* p;
	if (atomic_fetch_sub_explicit(&budget, 1, memory_order_relaxed) <= 0)
		return;
	p = "kanso-gmp-fence: fstatat ";
	while (*p != '\0' && n + 1 < sizeof(buf))
		buf[n++] = *p++;
	while (why != NULL && *why != '\0' && n + 1 < sizeof(buf))
		buf[n++] = *why++;
	if (n + 1 < sizeof(buf))
		buf[n++] = ' ';
	while (path != NULL && *path != '\0' && n + 2 < sizeof(buf))
		buf[n++] = *path++;
	buf[n++] = '\n';
	(void)!write(STDERR_FILENO, buf, n);
}

struct slot {
	char path[PATH_CAP];
	int fd;
};

static struct slot g_slots[SLOT_CAP];
static atomic_int g_nslots;
static atomic_int g_armed;
/* pid that owns g_slots' mapped-file snapshot. A fork or clone keeps
 * the parent's pid here, so the child snapshots again at its own
 * filter install. pthread_atfork does not run for the raw clone the
 * fork server uses. */
static atomic_int g_mapped_pid;

/* The stub reads these. Names stay stable for the asm. */
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_resume_openat;
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_resume_readlink;
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_resume_default;
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_resume_store;
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_op_new;
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_vt_counted;
__attribute__((visibility("hidden"))) void* kanso_gmp_fstatat_vt_trap;

extern intptr_t kanso_gmp_newfstatat_trap(const struct seccomp_data* args,
	void* aux);

/* Entered by an indirect jump from the patched policy, with that
 * function's frame still live: rdi is the result slot, rsi is the
 * policy, edx is the syscall number. rbx is the saved result slot.
 * Do not touch rsp except for the operator-new call. */
__attribute__((naked, visibility("hidden")))
void kanso_gmp_fstatat_stub(void)
{
	__asm__ volatile(
		"cmpl $262, %edx\n\t"
		"je 1f\n\t"
		"cmpl $0x10b, %edx\n\t"
		"je 2f\n\t"
		"cmpl $0x101, %edx\n\t"
		"jne 3f\n\t"
		"jmp *kanso_gmp_fstatat_resume_openat(%rip)\n\t"
		"2:\n\t"
		"jmp *kanso_gmp_fstatat_resume_readlink(%rip)\n\t"
		"3:\n\t"
		"jmp *kanso_gmp_fstatat_resume_default(%rip)\n\t"
		"1:\n\t"
		"movq 0x18(%rsi), %r14\n\t"
		"movl $0x30, %edi\n\t"
		"call *kanso_gmp_fstatat_op_new(%rip)\n\t"
		"testq %rax, %rax\n\t"
		"jnz 4f\n\t"
		"movl $262, %edx\n\t"
		"jmp 3b\n\t"
		"4:\n\t"
		"movabs $0x100000001, %rcx\n\t"
		"movq %rcx, 0x8(%rax)\n\t"
		"movq kanso_gmp_fstatat_vt_counted(%rip), %rcx\n\t"
		"movq %rcx, (%rax)\n\t"
		"leaq 0x10(%rax), %rcx\n\t"
		"movq kanso_gmp_fstatat_vt_trap(%rip), %rdx\n\t"
		"movq %rdx, 0x10(%rax)\n\t"
		"leaq kanso_gmp_newfstatat_trap(%rip), %rdx\n\t"
		"jmp *kanso_gmp_fstatat_resume_store(%rip)\n\t"
	);
}

static long
raw_fstat(int fd, void* buf)
{
	long ret;
	__asm__ volatile("syscall"
		: "=a"(ret)
		: "a"((long)__NR_fstat), "D"((long)fd), "S"(buf)
		: "rcx", "r11", "memory");
	return ret;
}

static long
raw_openat(const char* path, int flags)
{
	long ret;
	register long r10 __asm__("r10") = 0;
	__asm__ volatile("syscall"
		: "=a"(ret)
		: "a"((long)__NR_openat), "D"((long)AT_FDCWD), "S"(path),
		  "d"((long)flags), "r"(r10)
		: "rcx", "r11", "memory");
	return ret;
}

static long
raw_read(int fd, void* buf, unsigned long n)
{
	long ret;
	__asm__ volatile("syscall"
		: "=a"(ret)
		: "a"((long)__NR_read), "D"((long)fd), "S"(buf), "d"(n)
		: "rcx", "r11", "memory");
	return ret;
}

static void
raw_close(int fd)
{
	long ret;
	__asm__ volatile("syscall"
		: "=a"(ret)
		: "a"((long)__NR_close), "D"((long)fd)
		: "rcx", "r11", "memory");
	(void)ret;
}

static void
log_line(const char* text)
{
	size_t n = 0;
	while (text[n] != '\0')
		n++;
	if (n > 0)
		(void)!write(STDERR_FILENO, text, n);
}

static int
same_bytes(const char* user, const char* held)
{
	size_t i;
	if (user == NULL || held == NULL || held[0] == '\0')
		return 0;
	for (i = 0; i < PATH_CAP; i++) {
		char c = user[i];
		if (c != held[i])
			return 0;
		if (c == '\0')
			return 1;
	}
	return 0;
}

int
kanso_gmp_fstatat_hold(const char* path, int fd)
{
	size_t n;
	int i;
	int count;
	struct slot* slot;
	if (path == NULL || path[0] != '/' || fd < 0)
		return -1;
	n = 0;
	while (path[n] != '\0') {
		if (n + 1 >= PATH_CAP)
			return -1;
		n++;
	}
	count = atomic_load_explicit(&g_nslots, memory_order_acquire);
	for (i = 0; i < count; i++) {
		if (same_bytes(path, g_slots[i].path)) {
			g_slots[i].fd = fd;
			return 0;
		}
	}
	if (count >= SLOT_CAP)
		return -1;
	slot = &g_slots[count];
	memcpy(slot->path, path, n + 1);
	slot->fd = fd;
	/* The path bytes are visible before the count moves. */
	atomic_store_explicit(&g_nslots, count + 1, memory_order_release);
	return 0;
}

/* /proc and cgroup paths stay closed. A mapped library is a regular
 * file, so a device node that happens to be mapped is not enough. */
static int
mapped_path_ok(const char* path)
{
	size_t n;
	if (path == NULL || path[0] != '/')
		return 0;
	n = 0;
	while (path[n] != '\0') {
		if (n + 1 >= PATH_CAP)
			return 0;
		n++;
	}
	if (strstr(path, " (deleted)") != NULL)
		return 0;
	if (strcmp(path, "/etc/passwd") == 0 || strcmp(path, "/etc/shadow") == 0)
		return 0;
	if (strncmp(path, "/sys/fs/cgroup", 14) == 0)
		return 0;
	if (strncmp(path, "/proc/", 6) == 0
		&& strcmp(path, "/proc/cpuinfo") != 0
		&& strcmp(path, "/proc/sys/crypto/fips_enabled") != 0)
		return 0;
	return 1;
}

static int
already_held(const char* path)
{
	int count = atomic_load_explicit(&g_nslots, memory_order_acquire);
	int i;
	for (i = 0; i < count; i++) {
		if (same_bytes(path, g_slots[i].path) && g_slots[i].fd >= 0)
			return 1;
	}
	return 0;
}

/* The GMP sweep closes fds inherited from the parent. A slot whose
 * fd is gone has to be reusable, or the child would fill the table
 * with dead entries and then skip the live library. */
static void
drop_dead_slots(void)
{
	int count = atomic_load_explicit(&g_nslots, memory_order_acquire);
	int i;
	int w = 0;
	for (i = 0; i < count; i++) {
		struct stat st;
		if (g_slots[i].path[0] == '\0' || g_slots[i].fd < 0)
			continue;
		if (fstat(g_slots[i].fd, &st) != 0)
			continue;
		if (w != i)
			g_slots[w] = g_slots[i];
		w++;
	}
	atomic_store_explicit(&g_nslots, w, memory_order_release);
}

/* Widevine stats the soname under /lib64 or /usr/lib64. maps names the
 * file the kernel mapped, often /lib or the versioned file. Hold the
 * soname string only when opening it yields the same inode. */
static const char* const k_alias_dir[] = {
	"/lib64/",
	"/usr/lib64/",
	"/lib/",
	"/usr/lib/",
};

static int
soname_ok(const char* name)
{
	size_t n = 0;
	if (name == NULL || name[0] == '\0' || name[0] == '.')
		return 0;
	while (name[n] != '\0') {
		if (name[n] == '/' || name[n] == '\\')
			return 0;
		n++;
		if (n >= 128)
			return 0;
	}
	return 1;
}

static int
vaddr_off(const Elf64_Phdr* ph, int nph, uint64_t vaddr, uint64_t* off)
{
	int i;
	for (i = 0; i < nph; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		if (vaddr < ph[i].p_vaddr)
			continue;
		if (vaddr >= ph[i].p_vaddr + ph[i].p_filesz)
			continue;
		*off = ph[i].p_offset + (vaddr - ph[i].p_vaddr);
		return 0;
	}
	return -1;
}

static int
read_soname(int fd, char* out, size_t cap)
{
	Elf64_Ehdr eh;
	Elf64_Phdr ph[48];
	Elf64_Dyn dyn[192];
	uint64_t str_addr = 0;
	uint64_t str_off = 0;
	uint64_t name_off = (uint64_t)-1;
	int i;
	int nph;
	ssize_t n;
	if (cap < 2)
		return -1;
	if (pread(fd, &eh, sizeof(eh), 0) != (ssize_t)sizeof(eh))
		return -1;
	if (eh.e_ident[EI_MAG0] != ELFMAG0 || eh.e_ident[EI_MAG1] != ELFMAG1
		|| eh.e_ident[EI_MAG2] != ELFMAG2 || eh.e_ident[EI_MAG3] != ELFMAG3)
		return -1;
	if (eh.e_ident[EI_CLASS] != ELFCLASS64)
		return -1;
	if (eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_phnum == 0
		|| eh.e_phnum > 48 || eh.e_phoff <= 0 || eh.e_phoff > (1 << 20))
		return -1;
	nph = (int)eh.e_phnum;
	n = pread(fd, ph, (size_t)nph * sizeof(Elf64_Phdr), (off_t)eh.e_phoff);
	if (n != (ssize_t)((size_t)nph * sizeof(Elf64_Phdr)))
		return -1;
	for (i = 0; i < nph; i++) {
		size_t bytes;
		int ndyn;
		int d;
		if (ph[i].p_type != PT_DYNAMIC || ph[i].p_filesz < sizeof(Elf64_Dyn))
			continue;
		bytes = ph[i].p_filesz;
		if (bytes > sizeof(dyn))
			bytes = sizeof(dyn);
		n = pread(fd, dyn, bytes, (off_t)ph[i].p_offset);
		if (n < (ssize_t)sizeof(Elf64_Dyn))
			return -1;
		ndyn = (int)((size_t)n / sizeof(Elf64_Dyn));
		for (d = 0; d < ndyn; d++) {
			if (dyn[d].d_tag == DT_NULL)
				break;
			if (dyn[d].d_tag == DT_STRTAB)
				str_addr = dyn[d].d_un.d_ptr;
			else if (dyn[d].d_tag == DT_SONAME)
				name_off = dyn[d].d_un.d_val;
		}
		break;
	}
	if (str_addr == 0 || name_off == (uint64_t)-1)
		return -1;
	if (vaddr_off(ph, nph, str_addr + name_off, &str_off) != 0)
		return -1;
	n = pread(fd, out, cap - 1, (off_t)str_off);
	if (n <= 0)
		return -1;
	out[n] = '\0';
	for (i = 0; i < n; i++) {
		if (out[i] == '\0')
			return soname_ok(out) ? 0 : -1;
	}
	return -1;
}

static int
hold_same_inode(const char* path, const struct stat* base)
{
	int fd;
	struct stat st;
	if (path == NULL || already_held(path) || !mapped_path_ok(path))
		return 0;
	/* The soname path is often a symlink to the mapped file. */
	fd = (int)raw_openat(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
		|| st.st_dev != base->st_dev || st.st_ino != base->st_ino) {
		raw_close(fd);
		return 0;
	}
	if (kanso_gmp_fstatat_hold(path, fd) != 0) {
		raw_close(fd);
		return 0;
	}
	return 1;
}

static int
hold_soname_aliases(void)
{
	int count = atomic_load_explicit(&g_nslots, memory_order_acquire);
	int added = 0;
	int i;
	for (i = 0; i < count; i++) {
		struct stat st;
		char soname[128];
		const char* base;
		size_t d;
		if (g_slots[i].path[0] == '\0' || g_slots[i].fd < 0)
			continue;
		if (fstat(g_slots[i].fd, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		if (read_soname(g_slots[i].fd, soname, sizeof(soname)) != 0) {
			base = strrchr(g_slots[i].path, '/');
			base = base == NULL ? g_slots[i].path : base + 1;
			if (!soname_ok(base))
				continue;
			memcpy(soname, base, strlen(base) + 1);
		}
		for (d = 0; d < sizeof(k_alias_dir) / sizeof(k_alias_dir[0]); d++) {
			char path[PATH_CAP];
			int n = snprintf(path, sizeof(path), "%s%s",
				k_alias_dir[d], soname);
			if (n <= 0 || n >= (int)sizeof(path))
				continue;
			added += hold_same_inode(path, &st);
		}
	}
	return added;
}

static long
raw_getpid(void)
{
	long ret;
	__asm__ volatile("syscall"
		: "=a"(ret)
		: "a"((long)__NR_getpid)
		: "rcx", "r11", "memory");
	return ret;
}

void
kanso_gmp_fstatat_hold_mapped(void)
{
	char chunk[2048];
	char line[PATH_CAP + 64];
	int maps;
	int li = 0;
	int held = 0;
	int pid;
	long nread;
	pid = (int)raw_getpid();
	if (pid <= 0)
		return;
	if (atomic_exchange_explicit(&g_mapped_pid, pid, memory_order_acq_rel)
		== pid)
		return;
	drop_dead_slots();
	maps = (int)raw_openat("/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (maps < 0) {
		atomic_store_explicit(&g_mapped_pid, 0, memory_order_release);
		return;
	}
	while ((nread = raw_read(maps, chunk, sizeof(chunk))) > 0) {
		long i;
		for (i = 0; i < nread; i++) {
			char c = chunk[i];
			const char* path;
			int fd;
			struct stat st;
			if (c != '\n' && li < (int)sizeof(line) - 1) {
				line[li++] = c;
				continue;
			}
			line[li] = '\0';
			li = 0;
			if (c != '\n')
				continue;
			path = strstr(line, " /");
			if (path == NULL)
				continue;
			path++;
			if (!mapped_path_ok(path) || already_held(path))
				continue;
			/* No O_NOFOLLOW. maps names the path the kernel mapped,
			 * and libc is often a symlink at that path. */
			fd = (int)raw_openat(path, O_RDONLY | O_CLOEXEC);
			if (fd < 0)
				continue;
			if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
				raw_close(fd);
				continue;
			}
			if (kanso_gmp_fstatat_hold(path, fd) != 0)
				raw_close(fd);
			else
				held++;
		}
	}
	raw_close(maps);
	held += hold_soname_aliases();
	{
		char msg[80];
		int n = snprintf(msg, sizeof(msg),
			"kanso-gmp-fence: fstatat mapped %d\n", held);
		if (n > 0)
			(void)!write(STDERR_FILENO, msg, (size_t)n);
	}
}

void
kanso_gmp_fstatat_open_fixed(void)
{
	size_t i;
	for (i = 0; i < sizeof(k_fixed) / sizeof(k_fixed[0]); i++) {
		int fd = (int)syscall(SYS_openat, AT_FDCWD, k_fixed[i],
			O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0);
		if (fd < 0)
			continue;
		if (kanso_gmp_fstatat_hold(k_fixed[i], fd) != 0)
			close(fd);
	}
}

static int
lookup(const char* path)
{
	int count = atomic_load_explicit(&g_nslots, memory_order_acquire);
	int i;
	for (i = 0; i < count; i++) {
		if (same_bytes(path, g_slots[i].path))
			return g_slots[i].fd;
	}
	return -1;
}

intptr_t
kanso_gmp_newfstatat_trap(const struct seccomp_data* args, void* aux)
{
	int64_t dirfd;
	const char* path;
	void* buf;
	uint64_t raw_flags;
	int flags;
	int fd;
	long rv;
	(void)aux;
	if (args == NULL)
		return -EFAULT;
	dirfd = (int64_t)args->args[0];
	path = (const char*)(uintptr_t)args->args[1];
	buf = (void*)(uintptr_t)args->args[2];
	raw_flags = args->args[3];
	/* The kernel's flag word is 32 bits. A high bit is not a flag we know. */
	if ((raw_flags & ~0xffffffffull) != 0 || buf == NULL)
		return (raw_flags & ~0xffffffffull) != 0 ? -EINVAL : -EFAULT;
	flags = (int)raw_flags;

	/* fstat of a descriptor the process already has. No path. */
	if (dirfd != (int64_t)AT_FDCWD && (flags & AT_EMPTY_PATH) != 0
		&& path != NULL && path[0] == '\0') {
		if ((flags & ~(AT_EMPTY_PATH | AT_NO_AUTOMOUNT | AT_SYMLINK_NOFOLLOW))
			!= 0)
			return -EINVAL;
		if (dirfd < 0 || dirfd > 0x7fffffff)
			return -EBADF;
		rv = raw_fstat((int)dirfd, buf);
		return rv < 0 ? rv : 0;
	}

	if (path == NULL)
		return -EFAULT;
	/* A relative path, or a path hanging off some other directory,
	 * is not resolved. The kernel does not see it. */
	if (path[0] != '/')
		return -ENOENT;
	if ((flags & ~(AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT)) != 0)
		return -EINVAL;

	fd = lookup(path);
	if (fd < 0) {
		log_deny("deny", path);
		return -ENOENT;
	}
	rv = raw_fstat(fd, buf);
	if (rv == -EBADF) {
		/* The startup sweep closed a descriptor we opened ourselves. */
		log_deny("stale", path);
		return -ENOENT;
	}
	return rv < 0 ? rv : 0;
}

struct arm_hit {
	uintptr_t base;
	int found;
};

static int
phdr_find(struct dl_phdr_info* info, size_t size, void* data)
{
	struct arm_hit* hit = data;
	const char* name;
	size_t n;
	(void)size;
	name = info->dlpi_name;
	if (name == NULL)
		return 0;
	n = 0;
	while (name[n] != '\0')
		n++;
	if (n < 16 || strcmp(name + (n - 16), "libmozsandbox.so") != 0)
		return 0;
	hit->base = (uintptr_t)info->dlpi_addr;
	hit->found = 1;
	return 1;
}

static int
write_jump(void* site)
{
	unsigned char* p = site;
	uintptr_t dest = (uintptr_t)kanso_gmp_fstatat_stub;
	int i;
	p[0] = 0x48;
	p[1] = 0xb8;
	for (i = 0; i < 8; i++)
		p[2 + i] = (unsigned char)((dest >> (8 * i)) & 0xff);
	p[10] = 0xff;
	p[11] = 0xe0;
	for (i = 12; i < 20; i++)
		p[i] = 0x90;
	return 0;
}

int
kanso_gmp_fstatat_arm(void)
{
	struct arm_hit hit;
	unsigned char* site;
	uintptr_t base;
	long page;
	uintptr_t start;
	if (atomic_load_explicit(&g_armed, memory_order_acquire))
		return 0;
	memset(&hit, 0, sizeof(hit));
	dl_iterate_phdr(phdr_find, &hit);
	if (!hit.found)
		return -1;
	base = hit.base;
	if (memcmp((void*)(base + k_build_id_off), k_build_id, sizeof(k_build_id))
		!= 0) {
		log_line("kanso-gmp-fence: fstatat policy skip build\n");
		return -1;
	}
	site = (unsigned char*)(base + k_site_off);
	if (memcmp(site, k_site, sizeof(k_site)) != 0) {
		/* Our own jump means a previous arm won the race. */
		if (site[0] == 0x48 && site[1] == 0xb8 && site[10] == 0xff
			&& site[11] == 0xe0) {
			atomic_store_explicit(&g_armed, 1, memory_order_release);
			return 0;
		}
		log_line("kanso-gmp-fence: fstatat policy skip bytes\n");
		return -1;
	}
	kanso_gmp_fstatat_resume_openat = (void*)(base + k_openat_off);
	kanso_gmp_fstatat_resume_readlink = (void*)(base + k_readlink_off);
	kanso_gmp_fstatat_resume_default = (void*)(base + k_default_off);
	kanso_gmp_fstatat_resume_store = (void*)(base + k_store_off);
	kanso_gmp_fstatat_op_new = (void*)(base + k_new_off);
	kanso_gmp_fstatat_vt_counted = (void*)(base + k_vt_counted);
	kanso_gmp_fstatat_vt_trap = (void*)(base + k_vt_trap);
	page = sysconf(_SC_PAGESIZE);
	if (page < 4096)
		page = 4096;
	start = (uintptr_t)site & ~((uintptr_t)page - 1);
	if (mprotect((void*)start, (size_t)page, PROT_READ | PROT_WRITE | PROT_EXEC)
		!= 0) {
		log_line("kanso-gmp-fence: fstatat policy skip mprotect\n");
		return -1;
	}
	write_jump(site);
	__builtin___clear_cache((char*)site, (char*)site + sizeof(k_site));
	if (mprotect((void*)start, (size_t)page, PROT_READ | PROT_EXEC) != 0)
		log_line("kanso-gmp-fence: fstatat policy exec restore\n");
	atomic_store_explicit(&g_armed, 1, memory_order_release);
	log_line("kanso-gmp-fence: fstatat policy on\n");
	return 0;
}
