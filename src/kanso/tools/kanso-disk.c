/* Root helper for Drive Setup.
 * The desktop user cannot open /dev disks. This process can.
 * It accepts one request per connection on the abstract socket
 * "kanso/disk" and answers with a status number and one sentence.
 *
 *   SETUP <tab> /dev/disk <tab> label
 *   PROBE <tab> /dev/node
 *   MOUNT <tab> /dev/node
 *   UMOUNT <tab> /dev/node
 *   EXEC <count>
 *   <arg> ...
 *   IN <text or ->
 *
 * The caller has to be root or the account on the screen, outside every
 * jail. The disk Kanso runs from is found by device number and is never
 * changed. When it cannot be found, no disk is changed.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* Linux 6.5. The SDK's glibc is older than that. */
#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

static const char kSock[] = "kanso/disk";

/* Keep one useful tool line. Version banners are not a reason. */
static void
one_reason(char* text, size_t cap)
{
	char best[400];
	char* line;
	char* save;
	best[0] = '\0';
	if (text == NULL || cap == 0 || text[0] == '\0')
		return;
	line = text;
	while (line != NULL && line[0] != '\0') {
		char* nl = strchr(line, '\n');
		if (nl != NULL)
			*nl = '\0';
		while (*line == ' ' || *line == '\t')
			line++;
		save = line;
		if (save[0] == '\0' || strncmp(save, "mke2fs ", 7) == 0
				|| strncmp(save, "GNU Parted", 10) == 0) {
			line = nl != NULL ? nl + 1 : NULL;
			continue;
		}
		if (best[0] == '\0' || strstr(save, "invalid") != NULL
				|| strstr(save, "Error") != NULL || strstr(save, "error") != NULL
				|| strstr(save, "failed") != NULL) {
			snprintf(best, sizeof(best), "%s", save);
			if (strstr(save, "invalid") != NULL || strstr(save, "Error") != NULL
					|| strstr(save, "error") != NULL)
				break;
		}
		line = nl != NULL ? nl + 1 : NULL;
	}
	if (best[0] != '\0')
		snprintf(text, cap, "%s", best);
	else
		text[0] = '\0';
}

static void
trim(char* text)
{
	size_t n;
	char* start;
	if (text == NULL)
		return;
	n = strlen(text);
	while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r'
			|| text[n - 1] == ' ' || text[n - 1] == '\t'))
		text[--n] = '\0';
	start = text;
	while (*start == ' ' || *start == '\t')
		start++;
	if (start != text)
		memmove(text, start, strlen(start) + 1);
}

static int
read_line(int fd, char* buf, size_t cap)
{
	size_t n = 0;
	while (n + 1 < cap) {
		char c;
		ssize_t got = read(fd, &c, 1);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			break;
		if (c == '\n')
			break;
		buf[n++] = c;
	}
	buf[n] = '\0';
	return (int)n;
}

/* The whole disk behind a /sys/dev/block or /sys/class/block link. A
 * partition's folder sits inside its disk's folder. 0 on success. */
static int
disk_behind(const char* link, char* out, size_t cap)
{
	char real[PATH_MAX];
	char part[PATH_MAX + 16];
	char* base;
	size_t n;
	if (realpath(link, real) == NULL)
		return -1;
	snprintf(part, sizeof(part), "%s/partition", real);
	if (access(part, F_OK) == 0) {
		char* cut = strrchr(real, '/');
		if (cut == NULL)
			return -1;
		*cut = '\0';
	}
	base = strrchr(real, '/');
	if (base == NULL)
		return -1;
	base++;
	n = strlen(base);
	if (n == 0 || n >= cap)
		return -1;
	memcpy(out, base, n + 1);
	return 0;
}

static int
whole_disk(const char* base, char* out, size_t cap)
{
	char link[128];
	snprintf(link, sizeof(link), "/sys/class/block/%s", base);
	return disk_behind(link, out, cap);
}

/* 1 when disk holds the running system or the live medium, 0 when it does
 * not, -1 when no system disk could be found. /proc/mounts is no help: the
 * kernel names the root it mounted itself "/dev/root". A live system's root
 * is an overlay with no device, and its medium is the disk. */
static int
boot_disk(const char* disk)
{
	static const char* points[] = {"/", "/run/live/medium", "/boot",
		"/boot/efi", "/data", NULL};
	int found = 0;
	size_t i;
	for (i = 0; points[i] != NULL; i++) {
		struct stat st;
		char link[64];
		char name[64];
		if (stat(points[i], &st) != 0 || major(st.st_dev) == 0)
			continue;
		snprintf(link, sizeof(link), "/sys/dev/block/%u:%u",
			major(st.st_dev), minor(st.st_dev));
		if (disk_behind(link, name, sizeof(name)) != 0)
			continue;
		if (strncmp(name, "loop", 4) == 0)
			continue;
		found = 1;
		if (strcmp(name, disk) == 0)
			return 1;
	}
	return found ? 0 : -1;
}

/* 0 when device is on a disk that may be changed. Otherwise an error, with
 * the sentence to show. boot says what does not happen to the boot disk. */
static int
refuse_boot(const char* device, const char* boot, char* message, size_t cap)
{
	char disk[64];
	int is;
	if (whole_disk(device + 5, disk, sizeof(disk)) != 0) {
		snprintf(message, cap, "That disk is not there.");
		return ENODEV;
	}
	is = boot_disk(disk);
	if (is == 0)
		return 0;
	if (is < 0)
		snprintf(message, cap, "Kanso could not tell which disk it was "
			"started from, so no disk was changed.");
	else
		snprintf(message, cap,
			"This is the disk Kanso was started from. It %s.", boot);
	return EPERM;
}

static int
safe_dev(const char* path, int whole_only)
{
	const char* base;
	size_t i;
	int digits;
	if (strncmp(path, "/dev/", 5) != 0)
		return 0;
	base = path + 5;
	if (base[0] == '\0' || strchr(base, '/') != NULL)
		return 0;
	for (i = 0; base[i] != '\0'; i++) {
		char c = base[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
				|| (c >= '0' && c <= '9')))
			return 0;
	}
	if (strncmp(base, "sd", 2) != 0 && strncmp(base, "vd", 2) != 0
			&& strncmp(base, "hd", 2) != 0 && strncmp(base, "nvme", 4) != 0
			&& strncmp(base, "mmcblk", 6) != 0)
		return 0;
	if (!whole_only)
		return 1;
	digits = 0;
	for (i = strlen(base); i > 0 && base[i - 1] >= '0' && base[i - 1] <= '9'; i--)
		digits = 1;
	if (!digits)
		return 1;
	if (strncmp(base, "nvme", 4) == 0 || strncmp(base, "mmcblk", 6) == 0)
		return strchr(base, 'p') == NULL;
	return 0;
}

static int
clean_label(const char* in, char* out, size_t cap)
{
	size_t n = 0;
	size_t i;
	if (in == NULL || in[0] == '\0')
		in = "Kanso";
	for (i = 0; in[i] != '\0' && n + 1 < cap && n < 16; i++) {
		char c = in[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
				|| (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_')
			out[n++] = c;
	}
	while (n > 0 && out[n - 1] == ' ')
		n--;
	out[n] = '\0';
	if (n == 0) {
		memcpy(out, "Kanso", 6);
	}
	return 0;
}

static int
run_capture(char* const argv[], const char* input, char* err, size_t errcap)
{
	int errp[2];
	int inp[2] = {-1, -1};
	pid_t pid;
	int status = 0;
	if (pipe(errp) != 0)
		return EIO;
	if (input != NULL && pipe(inp) != 0) {
		close(errp[0]);
		close(errp[1]);
		return EIO;
	}
	pid = fork();
	if (pid < 0) {
		close(errp[0]);
		close(errp[1]);
		if (input != NULL) {
			close(inp[0]);
			close(inp[1]);
		}
		return errno == 0 ? EIO : errno;
	}
	if (pid == 0) {
		if (input != NULL) {
			dup2(inp[0], 0);
			close(inp[0]);
			close(inp[1]);
		} else {
			int devnull = open("/dev/null", O_RDONLY);
			if (devnull >= 0) {
				dup2(devnull, 0);
				close(devnull);
			}
		}
		/* Both streams. A closed stdout pipe would kill parted. */
		dup2(errp[1], 1);
		dup2(errp[1], 2);
		close(errp[0]);
		close(errp[1]);
		if (chdir("/sys") != 0)
			_exit(126);
		execv(argv[0], argv);
		_exit(127);
	}
	close(errp[1]);
	if (input != NULL) {
		close(inp[0]);
		(void)write(inp[1], input, strlen(input));
		close(inp[1]);
	}
	err[0] = '\0';
	{
		char buf[512];
		ssize_t n;
		while ((n = read(errp[0], buf, sizeof(buf))) > 0) {
			size_t have = strlen(err);
			size_t take = (size_t)n;
			if (have + 1 >= errcap)
				continue;
			if (take > errcap - have - 1)
				take = errcap - have - 1;
			memcpy(err + have, buf, take);
			err[have + take] = '\0';
		}
		close(errp[0]);
	}
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	trim(err);
	one_reason(err, errcap);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	return EIO;
}

static int tool_path(const char* base, char* out, size_t cap);

/* stdout stays intact. one_reason() is only applied to stderr. */
static int
run_split(char* const argv[], char* out, size_t outcap, char* err, size_t errcap)
{
	int outp[2];
	int errp[2];
	pid_t pid;
	int status = 0;
	struct pollfd pf[2];
	if (pipe(outp) != 0 || pipe(errp) != 0)
		return EIO;
	pid = fork();
	if (pid < 0) {
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		return EIO;
	}
	if (pid == 0) {
		int devnull = open("/dev/null", O_RDONLY);
		if (devnull >= 0) {
			dup2(devnull, 0);
			close(devnull);
		}
		dup2(outp[1], 1);
		dup2(errp[1], 2);
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		if (chdir("/sys") != 0)
			_exit(126);
		execv(argv[0], argv);
		_exit(127);
	}
	close(outp[1]);
	close(errp[1]);
	if (out != NULL && outcap > 0)
		out[0] = '\0';
	if (err != NULL && errcap > 0)
		err[0] = '\0';
	pf[0].fd = outp[0];
	pf[0].events = POLLIN;
	pf[1].fd = errp[0];
	pf[1].events = POLLIN;
	while (pf[0].fd >= 0 || pf[1].fd >= 0) {
		int k;
		if (poll(pf, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (k = 0; k < 2; k++) {
			char* dest = k == 0 ? out : err;
			size_t cap = k == 0 ? outcap : errcap;
			char buf[512];
			ssize_t n;
			size_t have;
			size_t take;
			if (pf[k].fd < 0)
				continue;
			if ((pf[k].revents & (POLLIN | POLLHUP | POLLERR)) == 0)
				continue;
			n = read(pf[k].fd, buf, sizeof(buf));
			if (n <= 0) {
				close(pf[k].fd);
				pf[k].fd = -1;
				pf[k].events = 0;
				continue;
			}
			if (dest == NULL || cap < 2)
				continue;
			have = strlen(dest);
			if (have + 1 >= cap)
				continue;
			take = (size_t)n;
			if (take > cap - have - 1)
				take = cap - have - 1;
			memcpy(dest + have, buf, take);
			dest[have + take] = '\0';
		}
	}
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (out != NULL)
		trim(out);
	if (err != NULL && errcap > 0) {
		trim(err);
		one_reason(err, errcap);
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	return EIO;
}

static void
take_field(const char* text, const char* key, char* dest, size_t cap)
{
	size_t klen = strlen(key);
	const char* p = text;
	dest[0] = '\0';
	while (*p != '\0') {
		const char* nl = strchr(p, '\n');
		size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
		if (len >= klen && strncmp(p, key, klen) == 0) {
			size_t n = len - klen;
			size_t i;
			if (n >= cap)
				n = cap - 1;
			memcpy(dest, p + klen, n);
			dest[n] = '\0';
			for (i = 0; i < n; i++) {
				if (dest[i] == '\t' || dest[i] == '\r')
					dest[i] = ' ';
			}
			return;
		}
		if (nl == NULL)
			break;
		p = nl + 1;
	}
}

static int
probe_disk(const char* device, char* message, size_t cap)
{
	char blkid[128];
	char out[1024];
	char err[400];
	char type[64];
	char label[64];
	char partlabel[64];
	char pttype[32];
	char* args[6];
	if (!safe_dev(device, 0)) {
		snprintf(message, cap, "That device name is not allowed.");
		return EINVAL;
	}
	if (tool_path("blkid", blkid, sizeof(blkid)) != 0) {
		snprintf(message, cap, "This disk could not be read. blkid is missing.");
		return ENOENT;
	}
	args[0] = blkid;
	args[1] = "-p";
	args[2] = "-o";
	args[3] = "export";
	args[4] = (char*)device;
	args[5] = NULL;
	out[0] = '\0';
	(void)run_split(args, out, sizeof(out), err, sizeof(err));
	take_field(out, "TYPE=", type, sizeof(type));
	take_field(out, "LABEL=", label, sizeof(label));
	take_field(out, "PARTLABEL=", partlabel, sizeof(partlabel));
	if (partlabel[0] == '\0')
		take_field(out, "PART_ENTRY_NAME=", partlabel, sizeof(partlabel));
	take_field(out, "PTTYPE=", pttype, sizeof(pttype));
	if (pttype[0] == '\0')
		take_field(out, "PART_ENTRY_SCHEME=", pttype, sizeof(pttype));
	if (type[0] == '\0' && pttype[0] == '\0') {
		snprintf(message, cap, "This partition has no filesystem yet.");
		return ENOENT;
	}
	snprintf(message, cap, "%s\t%s\t%s\t%s", type, label, partlabel, pttype);
	return 0;
}

static int
fs_mountable(const char* type)
{
	static const char* names[] = {
		"ext2", "ext3", "ext4", "vfat", "fat", "msdos", "ntfs", "ntfs3",
		"iso9660", "udf", "btrfs", "exfat", "xfs", NULL
	};
	size_t i;
	for (i = 0; names[i] != NULL; i++) {
		if (strcmp(type, names[i]) == 0)
			return 1;
	}
	return 0;
}

static int
kernel_has_fs(const char* type)
{
	FILE* file = fopen("/proc/filesystems", "r");
	char line[128];
	if (file == NULL)
		return 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		char* p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (strncmp(p, "nodev", 5) == 0)
			continue;
		trim(p);
		if (strcmp(p, type) == 0) {
			fclose(file);
			return 1;
		}
	}
	fclose(file);
	return 0;
}

static void
leaf_name(const char* label, const char* device, char* out, size_t cap)
{
	const char* src = (label != NULL && label[0] != '\0') ? label : device + 5;
	size_t n = 0;
	size_t i;
	size_t start;
	for (i = 0; src[i] != '\0' && n + 1 < cap && n < 64; i++) {
		char c = src[i];
		if (c == '/' || c == '\\')
			c = '_';
		if (c == '\t' || c == '\n' || c == '\r')
			continue;
		out[n++] = c;
	}
	while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '.'))
		n--;
	start = 0;
	while (start < n && (out[start] == ' ' || out[start] == '.'))
		start++;
	if (start > 0) {
		memmove(out, out + start, n - start);
		n -= start;
	}
	out[n] = '\0';
	if (n == 0)
		snprintf(out, cap, "disk");
}

static int
mkdir_owned(const char* path, mode_t mode, uid_t uid, gid_t gid)
{
	struct stat st;
	if (mkdir(path, mode) != 0 && errno != EEXIST)
		return -1;
	if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode))
		return -1;
	if (chown(path, uid, gid) != 0 || chmod(path, mode) != 0)
		return -1;
	return 0;
}

static void
unescape_field(const char* in, size_t n, char* out, size_t cap)
{
	size_t i = 0;
	size_t o = 0;
	while (i < n && o + 1 < cap) {
		if (in[i] == '\\' && i + 3 < n
				&& in[i + 1] >= '0' && in[i + 1] <= '7'
				&& in[i + 2] >= '0' && in[i + 2] <= '7'
				&& in[i + 3] >= '0' && in[i + 3] <= '7') {
			out[o++] = (char)((in[i + 1] - '0') * 64
				+ (in[i + 2] - '0') * 8 + (in[i + 3] - '0'));
			i += 4;
		} else
			out[o++] = in[i++];
	}
	out[o] = '\0';
}

static int
mount_where(const char* device, char* point, size_t cap)
{
	FILE* file = fopen("/proc/mounts", "r");
	char line[512];
	if (file == NULL)
		return 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		char* sp;
		char source[256];
		size_t n;
		sp = strchr(line, ' ');
		if (sp == NULL)
			continue;
		n = (size_t)(sp - line);
		unescape_field(line, n, source, sizeof(source));
		if (strcmp(source, device) != 0)
			continue;
		sp++;
		n = strcspn(sp, " \n");
		unescape_field(sp, n, point, cap);
		fclose(file);
		return 1;
	}
	fclose(file);
	return 0;
}

static int
mount_volume(const char* device, uid_t uid, gid_t gid, char* message, size_t cap)
{
	char info[256];
	char type[64];
	char label[64];
	char leaf[80];
	char home[80];
	char point[160];
	int homefd;
	int pointfd;
	char target[64];
	struct stat before;
	struct stat after;
	char* tab;
	char* tab2;
	int status;
	if (!safe_dev(device, 0)) {
		snprintf(message, cap, "That device name is not allowed.");
		return EINVAL;
	}
	status = refuse_boot(device, "cannot be changed", message, cap);
	if (status != 0)
		return status;
	if (mount_where(device, point, sizeof(point))) {
		snprintf(message, cap, "This partition is already mounted at %s.", point);
		return 0;
	}
	status = probe_disk(device, info, sizeof(info));
	if (status != 0) {
		snprintf(message, cap, "%s", info);
		return status;
	}
	tab = strchr(info, '\t');
	type[0] = '\0';
	label[0] = '\0';
	if (tab != NULL) {
		size_t n = (size_t)(tab - info);
		if (n >= sizeof(type))
			n = sizeof(type) - 1;
		memcpy(type, info, n);
		type[n] = '\0';
		tab2 = strchr(tab + 1, '\t');
		if (tab2 != NULL) {
			n = (size_t)(tab2 - (tab + 1));
			if (n >= sizeof(label))
				n = sizeof(label) - 1;
			memcpy(label, tab + 1, n);
			label[n] = '\0';
		}
	}
	if (!fs_mountable(type)) {
		snprintf(message, cap,
			"This partition has no filesystem that can be mounted.");
		return EINVAL;
	}
	if (!kernel_has_fs(type)) {
		snprintf(message, cap,
			"This partition is %s, but Kanso cannot mount that filesystem.",
			type);
		return ENODEV;
	}
	if (mkdir_owned("/run/kanso", 0755, 0, 0) != 0
			|| mkdir_owned("/run/kanso/volumes", 0755, 0, 0) != 0) {
		snprintf(message, cap, "The place for volumes could not be prepared.");
		return EIO;
	}
	snprintf(home, sizeof(home), "/run/kanso/volumes/%u", (unsigned)uid);
	if (mkdir_owned(home, 0700, uid, gid) != 0) {
		snprintf(message, cap, "The place for volumes could not be prepared.");
		return EIO;
	}
	leaf_name(label, device, leaf, sizeof(leaf));
	snprintf(point, sizeof(point), "%s/%s", home, leaf);
	/* The account owns home and could put a symlink where the folder goes.
	 * So the folder is opened without following one, and every step after
	 * that uses the open folder instead of its path. */
	homefd = open(home, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (homefd < 0) {
		snprintf(message, cap, "The place for volumes could not be prepared.");
		return EIO;
	}
	pointfd = -1;
	if (mkdirat(homefd, leaf, 0755) == 0 || errno == EEXIST)
		pointfd = openat(homefd, leaf,
			O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (pointfd < 0 || fstat(pointfd, &before) != 0
			|| fchown(pointfd, uid, gid) != 0) {
		if (pointfd >= 0)
			close(pointfd);
		unlinkat(homefd, leaf, AT_REMOVEDIR);
		close(homefd);
		snprintf(message, cap, "The folder for this partition could not be created.");
		return EIO;
	}
	snprintf(target, sizeof(target), "/proc/self/fd/%d", pointfd);
	if (mount(device, target, type, MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) != 0) {
		int err = errno;
		close(pointfd);
		unlinkat(homefd, leaf, AT_REMOVEDIR);
		close(homefd);
		snprintf(message, cap, "Could not mount this partition. %s", strerror(err));
		return err == 0 ? EIO : err;
	}
	close(pointfd);
	/* The ext4 root is owned by root. The person who mounted it can use it. */
	pointfd = openat(homefd, leaf,
		O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (pointfd >= 0) {
		if (fstat(pointfd, &after) == 0 && after.st_dev != before.st_dev)
			(void)fchown(pointfd, uid, gid);
		close(pointfd);
	}
	close(homefd);
	snprintf(message, cap, "This partition is mounted at %s.", point);
	return 0;
}

static int
unmount_volume(const char* device, char* message, size_t cap)
{
	char point[256];
	int status;
	if (!safe_dev(device, 0)) {
		snprintf(message, cap, "That device name is not allowed.");
		return EINVAL;
	}
	status = refuse_boot(device, "stays mounted", message, cap);
	if (status != 0)
		return status;
	if (!mount_where(device, point, sizeof(point))) {
		snprintf(message, cap, "This partition is not mounted.");
		return 0;
	}
	if (strcmp(point, "/") == 0 || strncmp(point, "/run/live", 9) == 0) {
		snprintf(message, cap,
			"This is the disk Kanso was started from. It stays mounted.");
		return EPERM;
	}
	if (umount2(point, 0) != 0) {
		int err = errno;
		snprintf(message, cap, "Could not unmount this partition. %s",
			strerror(err));
		return err == 0 ? EIO : err;
	}
	if (strncmp(point, "/run/kanso/volumes/", 19) == 0)
		rmdir(point);
	snprintf(message, cap, "This partition was unmounted.");
	return 0;
}

static int
tool_path(const char* base, char* out, size_t cap)
{
	static const char* dirs[] = {"/usr/sbin/", "/sbin/", "/usr/bin/", "/bin/", NULL};
	size_t i;
	for (i = 0; dirs[i] != NULL; i++) {
		snprintf(out, cap, "%s%s", dirs[i], base);
		if (access(out, X_OK) == 0)
			return 0;
	}
	out[0] = '\0';
	return -1;
}

static int
allowed_tool(const char* base)
{
	static const char* names[] = {
		"parted", "mkfs.ext2", "mkfs.ext3", "mkfs.ext4", "mke2fs",
		"mkfs.vfat", "mkfs.ntfs", "resize2fs", "ntfsresize",
		"partprobe", "blkid", "tune2fs", NULL
	};
	size_t i;
	for (i = 0; names[i] != NULL; i++) {
		if (strcmp(base, names[i]) == 0)
			return 1;
	}
	return 0;
}

/* 1 when every argument but the tool and the device is in the list. */
static int
only_args(char* const* args, int count, const char* const* names)
{
	int i;
	for (i = 1; i < count; i++) {
		size_t k;
		if (strncmp(args[i], "/dev/", 5) == 0)
			continue;
		for (k = 0; names[k] != NULL && strcmp(args[i], names[k]) != 0; k++)
			;
		if (names[k] == NULL)
			return 0;
	}
	return 1;
}

/* The forms of the tools that only read. Anything else is a write, so a
 * form nobody thought of cannot reach the boot disk. */
static int
only_reads(const char* tool, char* const* args, int count)
{
	static const char* const parted[] = {"-s", "-m", "unit", "B", "print", NULL};
	static const char* const resize[] = {"-f", "-P", NULL};
	static const char* const ntfs[] = {"-f", "-P", "--info", NULL};
	static const char* const tune[] = {"-l", NULL};
	static const char* const none[] = {NULL};
	int i;
	int asks = 0;
	if (strcmp(tool, "blkid") == 0)
		return 1;
	if (strcmp(tool, "partprobe") == 0)
		return only_args(args, count, none);
	for (i = 1; i < count; i++) {
		if (strcmp(args[i], "print") == 0 || strcmp(args[i], "-P") == 0
				|| strcmp(args[i], "-l") == 0)
			asks = 1;
	}
	if (!asks)
		return 0;
	if (strcmp(tool, "parted") == 0)
		return only_args(args, count, parted);
	if (strcmp(tool, "resize2fs") == 0)
		return only_args(args, count, resize);
	if (strcmp(tool, "ntfsresize") == 0) {
		/* -P is progress here. Only --info makes it a question. */
		for (i = 1; i < count && strcmp(args[i], "--info") != 0; i++)
			;
		return i < count && only_args(args, count, ntfs);
	}
	if (strcmp(tool, "tune2fs") == 0)
		return only_args(args, count, tune);
	return 0;
}

static void
partition_node(const char* diskpath, char* out, size_t cap)
{
	const char* base = diskpath + 5;
	const char* sep = "";
	if (strncmp(base, "nvme", 4) == 0 || strncmp(base, "mmcblk", 6) == 0)
		sep = "p";
	snprintf(out, cap, "%s%s1", diskpath, sep);
}

static int
setup_disk(const char* device, const char* label, char* message, size_t cap)
{
	char clean[32];
	char part[80];
	char err[400];
	char parted[128];
	char mkfs[128];
	char probe[128];
	char disk[64];
	int status;
	int i;
	if (!safe_dev(device, 1)
			|| (whole_disk(device + 5, disk, sizeof(disk)) == 0
				&& strcmp(disk, device + 5) != 0)) {
		snprintf(message, cap, "That is not a whole disk, so it was not changed.");
		return EINVAL;
	}
	status = refuse_boot(device, "cannot be changed", message, cap);
	if (status != 0)
		return status;
	clean_label(label, clean, sizeof(clean));
	if (tool_path("parted", parted, sizeof(parted)) != 0
			|| tool_path("mkfs.ext4", mkfs, sizeof(mkfs)) != 0) {
		snprintf(message, cap,
			"ext4 setup is not available. parted or mkfs.ext4 is missing.");
		return ENOENT;
	}
	{
		char* args[] = {
			(char*)parted, "-s", "--align", "optimal", (char*)device,
			"--", "mklabel", "gpt", NULL
		};
		if (run_capture(args, NULL, err, sizeof(err)) != 0) {
			snprintf(message, cap, "Could not prepare this disk.%s%s",
				err[0] ? " " : "", err);
			return EIO;
		}
	}
	{
		char* args[] = {
			(char*)parted, "-s", "--align", "optimal", (char*)device,
			"--", "mkpart", clean, "ext4", "1MiB", "-1MiB", NULL
		};
		if (run_capture(args, NULL, err, sizeof(err)) != 0) {
			snprintf(message, cap, "Could not create the partition.%s%s",
				err[0] ? " " : "", err);
			return EIO;
		}
	}
	if (tool_path("partprobe", probe, sizeof(probe)) == 0) {
		char* args[] = {probe, (char*)device, NULL};
		(void)run_capture(args, NULL, err, sizeof(err));
	}
	partition_node(device, part, sizeof(part));
	for (i = 0; i < 30 && access(part, F_OK) != 0; i++)
		usleep(100000);
	if (access(part, F_OK) != 0) {
		snprintf(message, cap,
			"The partition was requested, but %s did not appear.", part);
		return EIO;
	}
	{
		char* args[] = {
			(char*)mkfs, "-F", "-q", "-b", "4096", "-L", clean, part, NULL
		};
		if (run_capture(args, NULL, err, sizeof(err)) != 0) {
			snprintf(message, cap,
				"The partition exists, but formatting it as ext4 failed.%s%s",
				err[0] ? " " : "", err);
			return EIO;
		}
	}
	snprintf(message, cap,
		"This disk is ready. It has one ext4 partition named %s. "
		"ext4 is the recommended filesystem for Kanso.", clean);
	return 0;
}

static int
exec_request(int fd, int count, char* message, size_t cap)
{
	char line[512];
	int i;
	char* args[20];
	const char* path;
	const char* device = NULL;
	int read_only;
	char err[400];
	char input[512];
	int status;
	if (count < 1 || count > 16) {
		snprintf(message, cap, "The disk request was not understood.");
		return EINVAL;
	}
	for (i = 0; i < count; i++) {
		args[i] = NULL;
		if (read_line(fd, line, sizeof(line)) >= 0)
			args[i] = strdup(line);
		if (args[i] == NULL) {
			while (i-- > 0)
				free(args[i]);
			snprintf(message, cap, "The disk request was not understood.");
			return EIO;
		}
	}
	args[count] = NULL;
	input[0] = '\0';
	if (read_line(fd, line, sizeof(line)) >= 0 && strncmp(line, "IN ", 3) == 0) {
		if (strcmp(line + 3, "-") != 0)
			snprintf(input, sizeof(input), "%s\n", line + 3);
	}
	{
		char resolved[128];
		const char* base = strrchr(args[0], '/');
		base = base != NULL ? base + 1 : args[0];
		if (tool_path(base, resolved, sizeof(resolved)) != 0
				|| !allowed_tool(strrchr(resolved, '/') + 1)) {
			snprintf(message, cap, "That disk tool is not allowed.");
			status = EPERM;
			goto done;
		}
		free(args[0]);
		args[0] = strdup(resolved);
		path = args[0];
	}
	/* These tools take a file as readily as a disk, and parted can move to
	 * another disk half way. So exactly one argument may be a path, and it
	 * has to be a disk. A name without a slash is looked up in /sys, where
	 * nothing can be created (run_capture). */
	for (i = 1; i < count; i++) {
		if (strchr(args[i], '/') == NULL)
			continue;
		if (device != NULL || !safe_dev(args[i], 0)) {
			if (strncmp(args[i], "/dev/", 5) == 0)
				snprintf(message, cap, "That device name is not allowed.");
			else
				snprintf(message, cap, "A disk name cannot contain \"/\".");
			status = EINVAL;
			goto done;
		}
		device = args[i];
	}
	if (device == NULL) {
		snprintf(message, cap, "The disk request was not understood.");
		status = EINVAL;
		goto done;
	}
	read_only = only_reads(strrchr(path, '/') + 1, args, count);
	if (!read_only) {
		status = refuse_boot(device, "cannot be changed", message, cap);
		if (status != 0)
			goto done;
	}
	status = run_capture(args, input[0] ? input : NULL, err, sizeof(err));
	if (status == 0)
		snprintf(message, cap, "Done.");
	else if (strncmp(strrchr(path, '/') + 1, "mkfs", 4) == 0
			|| strcmp(strrchr(path, '/') + 1, "mke2fs") == 0)
		snprintf(message, cap, "Formatting did not finish.%s%s",
			err[0] ? " " : "", err);
	else
		snprintf(message, cap, "The disk change did not finish.%s%s",
			err[0] ? " " : "", err);
done:
	for (i = 0; i < count; i++)
		free(args[i]);
	return status;
}

static void
reply(int fd, int status, const char* message)
{
	char buf[700];
	int n = snprintf(buf, sizeof(buf), "%d\n%s\n", status,
		message != NULL ? message : "");
	if (n > 0)
		(void)write(fd, buf, (size_t)n);
}

/* The first line of a small file, or -1. */
static int
read_file(const char* path, char* buf, size_t cap)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;
	if (fd < 0)
		return -1;
	n = read(fd, buf, cap - 1);
	close(fd);
	if (n <= 0 || (size_t)n >= cap - 1)
		return -1;
	buf[n] = '\0';
	return (int)n;
}

/* 1 when the peer is root, or a process of the account on the screen that
 * is outside every jail. The same tests as Ctrl_PeerHost in PID 1: a jailed
 * program has the account's uid, a jail has its own mount namespace, and a
 * no-internet jail shows only in the cgroup. The pidfd is taken first and
 * checked last, so the pid in between is still the peer. */
static int
caller_allowed(int conn, struct ucred* cred)
{
	socklen_t len = sizeof(*cred);
	char path[64];
	char text[4096];
	char want[32];
	struct stat mine;
	struct stat theirs;
	int pidfd = -1;
	int ok;
	if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, cred, &len) != 0
			|| len != sizeof(*cred))
		return 0;
	if (cred->uid == 0)
		return 1;
	if (read_file("/run/kanso/active-uid", text, sizeof(text)) < 0)
		return 0;
	trim(text);
	snprintf(want, sizeof(want), "%u", (unsigned)cred->uid);
	if (strcmp(text, want) != 0)
		return 0;
	len = sizeof(pidfd);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERPIDFD, &pidfd, &len) != 0
			|| pidfd < 0)
		return 0;
	snprintf(path, sizeof(path), "/proc/%d/ns/mnt", (int)cred->pid);
	ok = cred->pid > 0 && stat("/proc/self/ns/mnt", &mine) == 0
		&& stat(path, &theirs) == 0 && mine.st_ino == theirs.st_ino
		&& mine.st_dev == theirs.st_dev;
	snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)cred->pid);
	if (ok)
		ok = read_file(path, text, sizeof(text)) > 0
			&& strstr(text, "/jail-") == NULL;
	if (syscall(SYS_pidfd_send_signal, pidfd, 0, NULL, 0) != 0)
		ok = 0;
	close(pidfd);
	return ok;
}

static void
serve(int conn)
{
	char line[512];
	char message[500];
	int status;
	struct ucred cred;
	struct timeval wait = {5, 0};
	/* One caller at a time: a silent one must not hold up the next. */
	(void)setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
	memset(&cred, 0, sizeof(cred));
	if (!caller_allowed(conn, &cred)) {
		(void)read_line(conn, line, sizeof(line));
		reply(conn, EPERM, "Only the person signed in can change disks.");
		close(conn);
		return;
	}
	if (read_line(conn, line, sizeof(line)) < 0) {
		close(conn);
		return;
	}
	message[0] = '\0';
	if (strncmp(line, "SETUP\t", 6) == 0) {
		char* device = line + 6;
		char* label = strchr(device, '\t');
		if (label != NULL)
			*label++ = '\0';
		status = setup_disk(device, label, message, sizeof(message));
	} else if (strncmp(line, "PROBE\t", 6) == 0) {
		status = probe_disk(line + 6, message, sizeof(message));
	} else if (strncmp(line, "MOUNT\t", 6) == 0) {
		status = mount_volume(line + 6, cred.uid, cred.gid, message,
			sizeof(message));
	} else if (strncmp(line, "UMOUNT\t", 7) == 0) {
		status = unmount_volume(line + 7, message, sizeof(message));
	} else if (strncmp(line, "EXEC ", 5) == 0) {
		status = exec_request(conn, atoi(line + 5), message, sizeof(message));
	} else {
		status = EINVAL;
		snprintf(message, sizeof(message), "The disk request was not understood.");
	}
	reply(conn, status, message);
	close(conn);
}

static int
daemon_main(void)
{
	int fd;
	struct sockaddr_un address;
	pid_t pid;
	if (geteuid() != 0) {
		fprintf(stderr, "kanso-disk: the helper has to run as root\n");
		return 1;
	}
	pid = fork();
	if (pid < 0)
		return 1;
	if (pid > 0)
		_exit(0);
	if (setsid() < 0)
		_exit(1);
	signal(SIGPIPE, SIG_IGN);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		_exit(1);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, kSock, sizeof(kSock) - 1);
	if (bind(fd, (struct sockaddr*)&address,
			(socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof(kSock))) != 0)
		_exit(errno == EADDRINUSE ? 0 : 1);
	if (listen(fd, 4) != 0)
		_exit(1);
	for (;;) {
		int conn = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
		if (conn < 0) {
			if (errno == EINTR)
				continue;
			_exit(1);
		}
		serve(conn);
	}
}

int
main(int argc, char** argv)
{
	char message[500];
	int status;
	if (argc == 4 && strcmp(argv[1], "--setup") == 0) {
		status = setup_disk(argv[2], argv[3], message, sizeof(message));
		fprintf(status == 0 ? stdout : stderr, "%s\n", message);
		return status == 0 ? 0 : 1;
	}
	if (argc == 1 || (argc == 2 && strcmp(argv[1], "--helper") == 0))
		return daemon_main();
	fprintf(stderr, "usage: kanso-disk --helper\n       kanso-disk --setup DEVICE LABEL\n");
	return 2;
}
