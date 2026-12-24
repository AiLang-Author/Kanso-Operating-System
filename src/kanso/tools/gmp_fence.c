/* Fenced mmap for two GMP plugins.
 *
 * The jail home is noexec on purpose: a file the program writes is not a
 * program. Firefox still downloads Widevine and OpenH264 into the profile
 * and dlopens them. Clearing noexec, or bind-mounting the live inode
 * executable, would let a rewrite of that inode be mapped executable.
 *
 * The fence is a snapshot. The path has to be one of the two plugin
 * names, under the profile, with no symlink in the walk. The bytes are
 * checked as an x86-64 shared object (no interpreter: a PIE renamed into
 * the slot is refused) and copied into a memfd. The memfd is sealed
 * against write, grow, shrink, and further seals. The caller maps that.
 *
 * KANSO_GMP_FENCE_PREFIX is the profile parent. The installed library
 * uses the jail home. Tests pass their own directory. There is no
 * environment override: the jailed process must not be able to point
 * the fence at a directory it chose.
 */

#define _GNU_SOURCE

#include "gmp_fence.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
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
#ifndef O_PATH
#define O_PATH 010000000
#endif

/* Suffix components are short on purpose. The compiled-in prefix is a
 * host path in tests, so its components may be longer and may contain
 * characters a profile name may not. "." and ".." are refused in both. */
enum { kCompMax = 64, kParts = 4, kNameMax = 255 };

static const char* kKind[] = {"gmp-widevinecdm", "gmp-gmpopenh264"};
static const char* kSoname[] = {"libwidevinecdm.so", "libgmpopenh264.so"};

static void
refuse(const char* why)
{
	int saved = errno;
	char line[128];
	int n = snprintf(line, sizeof(line), "kanso-gmp-fence: %s errno=%d\n", why, saved);
	if (n > 0) {
		size_t w = (size_t)n;
		if (w >= sizeof(line))
			w = sizeof(line) - 1;
		(void)!write(STDERR_FILENO, line, w);
	}
	errno = saved;
}

static int
component_ok(const char* s, size_t n, int dotfile)
{
	size_t i;
	if (n == 0 || n > kCompMax)
		return 0;
	if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
		return 0;
	if (s[0] == '.' && !dotfile)
		return 0;
	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
		if (!ok)
			return 0;
	}
	return 1;
}

static int
prefix_component_ok(const char* s, size_t n)
{
	if (n == 0 || n > kNameMax)
		return 0;
	if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
		return 0;
	return 1;
}

/* Absolute path, prefix, then profile / kind / version / soname. */
static int
split_fence(const char* path, const char* part[kParts], size_t len[kParts])
{
	static const char prefix[] = KANSO_GMP_FENCE_PREFIX;
	const char* p;
	const char* start;
	size_t n = 0;
	size_t i;
	if (path == NULL || path[0] != '/' || prefix[0] != '/')
		return 0;
	if (strncmp(path, prefix, sizeof(prefix) - 1) != 0)
		return 0;
	p = path + (sizeof(prefix) - 1);
	if (*p != '/')
		return 0;
	/* The prefix itself is compiled in. Reject a component of "." or
	 * ".." so a test prefix cannot climb out of its directory. */
	start = prefix + 1;
	while (*start != '\0') {
		const char* slash = strchr(start, '/');
		size_t cn = slash == NULL ? strlen(start) : (size_t)(slash - start);
		if (!prefix_component_ok(start, cn))
			return 0;
		if (slash == NULL)
			break;
		start = slash + 1;
	}
	p++;
	while (n < kParts) {
		const char* slash = strchr(p, '/');
		if (slash == NULL) {
			part[n] = p;
			len[n] = strlen(p);
			n++;
			break;
		}
		if (slash == p)
			return 0;
		part[n] = p;
		len[n] = (size_t)(slash - p);
		n++;
		p = slash + 1;
	}
	if (n != kParts || strchr(part[kParts - 1], '/') != NULL)
		return 0;
	for (i = 0; i < kParts; i++) {
		if (!component_ok(part[i], len[i], 0))
			return 0;
	}
	for (i = 0; i < sizeof(kKind) / sizeof(kKind[0]); i++) {
		if (len[1] == strlen(kKind[i]) && memcmp(part[1], kKind[i], len[1]) == 0
			&& len[3] == strlen(kSoname[i])
			&& memcmp(part[3], kSoname[i], len[3]) == 0)
			return 1;
	}
	return 0;
}

int
kanso_gmp_fence_matches(const char* path)
{
	const char* part[kParts];
	size_t len[kParts];
	return split_fence(path, part, len);
}

static int
read_full(int fd, unsigned char* buf, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t got = read(fd, buf + off, n - off);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0) {
			errno = EIO;
			return -1;
		}
		off += (size_t)got;
	}
	return 0;
}

static int
write_full(int fd, const unsigned char* buf, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t put = write(fd, buf + off, n - off);
		if (put < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (put == 0) {
			errno = EIO;
			return -1;
		}
		off += (size_t)put;
	}
	return 0;
}

/* Shared object, not a PIE. A PT_INTERP is how the kernel would exec it. */
static int
elf_plugin(const unsigned char* buf, size_t n)
{
	const Elf64_Ehdr* eh;
	uint64_t off;
	uint64_t bytes;
	uint16_t i;
	int executable = 0;
	if (n < sizeof(Elf64_Ehdr))
		return 0;
	eh = (const Elf64_Ehdr*)buf;
	if (eh->e_ident[EI_MAG0] != ELFMAG0 || eh->e_ident[EI_MAG1] != ELFMAG1
		|| eh->e_ident[EI_MAG2] != ELFMAG2 || eh->e_ident[EI_MAG3] != ELFMAG3)
		return 0;
	if (eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_ident[EI_DATA] != ELFDATA2LSB
		|| eh->e_ident[EI_VERSION] != EV_CURRENT)
		return 0;
	if (eh->e_type != ET_DYN || eh->e_machine != EM_X86_64 || eh->e_version != EV_CURRENT)
		return 0;
	if (eh->e_phentsize != sizeof(Elf64_Phdr) || eh->e_phnum == 0 || eh->e_phnum > 64)
		return 0;
	bytes = (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr);
	off = eh->e_phoff;
	if (off > n || bytes > n - off)
		return 0;
	for (i = 0; i < eh->e_phnum; i++) {
		const Elf64_Phdr* ph = (const Elf64_Phdr*)(buf + off) + i;
		if (ph->p_type == PT_INTERP)
			return 0;
		if (ph->p_type != PT_LOAD)
			continue;
		if (ph->p_filesz != 0
			&& (ph->p_offset > n || ph->p_filesz > n - ph->p_offset))
			return 0;
		if ((ph->p_flags & PF_X) != 0)
			executable = 1;
	}
	return executable;
}

static int
open_nofollow(const char* path)
{
	int dfd;
	const char* cursor;
	dfd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return -1;
	cursor = path + 1;
	while (*cursor != '\0') {
		const char* slash = strchr(cursor, '/');
		size_t n = slash == NULL ? strlen(cursor) : (size_t)(slash - cursor);
		char name[kNameMax + 1];
		int next;
		int last = slash == NULL;
		/* Intermediate directories are opened O_PATH. Search
		 * permission is enough; a directory mode of --x must not
		 * fail the walk. The plugin itself is opened for reading.
		 * O_DIRECTORY with O_NOFOLLOW returns ENOTDIR for a symlink
		 * here, so a directory is checked with fstat instead. */
		int flags = O_CLOEXEC | O_NOFOLLOW | (last ? O_RDONLY : O_PATH);
		if (n == 0 || n > kNameMax) {
			close(dfd);
			errno = EACCES;
			return -1;
		}
		memcpy(name, cursor, n);
		name[n] = '\0';
		next = openat(dfd, name, flags);
		close(dfd);
		if (next < 0)
			return -1;
		if (!last) {
			struct stat st;
			if (fstat(next, &st) != 0) {
				int err = errno;
				close(next);
				errno = err;
				return -1;
			}
			/* O_PATH|O_NOFOLLOW returns the symlink itself. */
			if (S_ISLNK(st.st_mode)) {
				close(next);
				errno = ELOOP;
				return -1;
			}
			if (!S_ISDIR(st.st_mode)) {
				close(next);
				errno = ENOTDIR;
				return -1;
			}
		}
		dfd = next;
		if (last)
			return dfd;
		cursor = slash + 1;
	}
	close(dfd);
	errno = EACCES;
	return -1;
}

int
kanso_gmp_fence_seal(const char* path)
{
	int fd = -1;
	int memfd = -1;
	unsigned char* buf = NULL;
	struct stat st;
	struct stat again;
	unsigned seals = F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL
		| F_SEAL_EXEC;

	if (!kanso_gmp_fence_matches(path)) {
		errno = ENOENT;
		return -1;
	}
	fd = open_nofollow(path);
	if (fd < 0) {
		if (errno == ELOOP)
			refuse("symlink");
		else
			refuse("open");
		return -1;
	}
	if (fstat(fd, &st) != 0)
		goto out;
	if (!S_ISREG(st.st_mode)) {
		errno = EACCES;
		refuse("not a regular file");
		goto out;
	}
	if (st.st_size <= 0 || (unsigned long long)st.st_size > KANSO_GMP_FENCE_MAX) {
		errno = EFBIG;
		refuse("size");
		goto out;
	}
	buf = malloc((size_t)st.st_size);
	if (buf == NULL) {
		errno = ENOMEM;
		refuse("memory");
		goto out;
	}
	if (read_full(fd, buf, (size_t)st.st_size) != 0) {
		refuse("read");
		goto out;
	}
	if (fstat(fd, &again) != 0)
		goto out;
	if (again.st_dev != st.st_dev || again.st_ino != st.st_ino
		|| again.st_size != st.st_size
		|| again.st_mtim.tv_sec != st.st_mtim.tv_sec
		|| again.st_mtim.tv_nsec != st.st_mtim.tv_nsec) {
		errno = EBUSY;
		refuse("changed while reading");
		goto out;
	}
	if (!elf_plugin(buf, (size_t)st.st_size)) {
		errno = ENOEXEC;
		refuse("not an x86-64 shared object");
		goto out;
	}
	memfd = memfd_create("kanso-gmp", MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_EXEC);
	if (memfd < 0) {
		refuse("memfd");
		goto out;
	}
	if (write_full(memfd, buf, (size_t)st.st_size) != 0) {
		refuse("memfd write");
		goto out_mem;
	}
	/* The write leaves the offset at the end. A reader that does not
	 * seek, which is what glibc's loader does with a broker fd, would
	 * see an empty file. */
	if (lseek(memfd, 0, SEEK_SET) != 0) {
		refuse("memfd seek");
		goto out_mem;
	}
	if (fcntl(memfd, F_ADD_SEALS, seals) != 0) {
		refuse("seal");
		goto out_mem;
	}
	free(buf);
	close(fd);
	return memfd;

out_mem:
	close(memfd);
	memfd = -1;
out:
	free(buf);
	if (fd >= 0)
		close(fd);
	return -1;
}
