/* Live initramfs /init. No shell. Finds the Kanso disc, mounts the
 * squashfs read-only, lays a tmpfs over it, and execs /sbin/init.
 * A failure prints the step and stays up. It does not reboot.
 *
 * Copyright © 2026 Sean Collins, 2 Paws Machine and Engineering. SCSL.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifndef KANSO_LABEL
#define KANSO_LABEL "KANSO_2026.4"
#endif

#ifndef MISC_MAJOR
#define MISC_MAJOR 10
#endif
#ifndef LOOP_MAJOR
#define LOOP_MAJOR 7
#endif
/* linux/loop.h names the ioctls and not this minor. */
#ifndef LOOP_CTRL_MINOR
#define LOOP_CTRL_MINOR 237
#endif

static int console_fd = -1;

static void say(const char *text)
{
	size_t n = strlen(text);
	ssize_t wrote = 0;
	if (console_fd >= 0)
		wrote = write(console_fd, text, n);
	if (write(2, text, n) < 0)
		wrote = -1;
	(void)wrote;
}

static void die(const char *step) __attribute__((noreturn));
static void die_msg(const char *text) __attribute__((noreturn));

static void die(const char *step)
{
	char buf[256];
	int err = errno;
	snprintf(buf, sizeof buf, "kanso-live: %s: %s\n", step, strerror(err));
	say(buf);
	for (;;)
		pause();
}

static void die_msg(const char *text)
{
	char buf[256];
	snprintf(buf, sizeof buf, "kanso-live: %s\n", text);
	say(buf);
	for (;;)
		pause();
}

static void must_mkdir(const char *path)
{
	if (mkdir(path, 0755) < 0 && errno != EEXIST)
		die(path);
}

static void must_mount(const char *src, const char *dst, const char *type,
		       unsigned long flags, const char *data, const char *step)
{
	if (mount(src, dst, type, flags, data) < 0)
		die(step);
}

/* Primary volume descriptor, sector 16. The id is 32 bytes at offset 40. */
static int label_matches(const char *node)
{
	char buf[128];
	char id[33];
	int fd;
	int n;
	ssize_t got;

	fd = open(node, O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return 0;
	got = pread(fd, buf, sizeof buf, 32768);
	close(fd);
	if (got != (ssize_t)sizeof buf)
		return 0;
	if (buf[0] != 1 || memcmp(buf + 1, "CD001", 5) != 0)
		return 0;
	memcpy(id, buf + 40, 32);
	id[32] = 0;
	n = 31;
	while (n >= 0 && id[n] == ' ') {
		id[n] = 0;
		n--;
	}
	return strcmp(id, KANSO_LABEL) == 0;
}

static int node_for_sys(const char *syspath, char *node, size_t nlen)
{
	char devfile[288];
	char text[64];
	char *name;
	int fd;
	int major, minor;
	ssize_t got;

	name = strrchr(syspath, '/');
	if (name == NULL || name[1] == 0)
		return -1;
	name++;
	snprintf(node, nlen, "/dev/%s", name);
	if (access(node, F_OK) == 0)
		return 0;
	snprintf(devfile, sizeof devfile, "%s/dev", syspath);
	fd = open(devfile, O_RDONLY);
	if (fd < 0)
		return -1;
	got = read(fd, text, sizeof text - 1);
	close(fd);
	if (got < 3)
		return -1;
	text[got] = 0;
	if (sscanf(text, "%d:%d", &major, &minor) != 2)
		return -1;
	if (mknod(node, S_IFBLK | 0600, makedev(major, minor)) < 0 && errno != EEXIST)
		return -1;
	return 0;
}

static int try_sys(const char *syspath, char *found, size_t foundlen)
{
	char node[80];
	if (node_for_sys(syspath, node, sizeof node) < 0)
		return 0;
	if (!label_matches(node))
		return 0;
	snprintf(found, foundlen, "%s", node);
	return 1;
}

static int prefix_ok(const char *name, const char *prefix)
{
	size_t n = strlen(prefix);
	return strncmp(name, prefix, n) == 0;
}

static int path_join(char *dst, size_t dstlen, const char *a, const char *b)
{
	size_t na = strlen(a);
	size_t nb = strlen(b);
	if (na + 1 + nb + 1 > dstlen)
		return -1;
	memcpy(dst, a, na);
	dst[na] = '/';
	memcpy(dst + na + 1, b, nb);
	dst[na + 1 + nb] = 0;
	return 0;
}

static int scan_once(char *found, size_t foundlen)
{
	static const char *prefs[] = { "sr", "sd", "nvme", "vd", NULL };
	char names[128][64];
	int count = 0;
	int i, p;
	DIR *block;
	struct dirent *de;

	block = opendir("/sys/block");
	if (block == NULL)
		return 0;
	while ((de = readdir(block)) != NULL && count < 128) {
		size_t namelen;
		if (de->d_name[0] == '.')
			continue;
		namelen = strlen(de->d_name);
		if (namelen == 0 || namelen >= sizeof names[0])
			continue;
		memcpy(names[count], de->d_name, namelen + 1);
		count++;
	}
	closedir(block);

	for (p = 0; prefs[p] != NULL; p++) {
		for (i = 0; i < count; i++) {
			char disk[96];
			DIR *parts;
			if (!prefix_ok(names[i], prefs[p]))
				continue;
			if (path_join(disk, sizeof disk, "/sys/block", names[i]) < 0)
				continue;
			if (try_sys(disk, found, foundlen))
				return 1;
			parts = opendir(disk);
			if (parts == NULL)
				continue;
			while ((de = readdir(parts)) != NULL) {
				char part[160];
				char partname[64];
				size_t pn;
				if (de->d_name[0] == '.')
					continue;
				pn = strlen(de->d_name);
				if (pn == 0 || pn >= sizeof partname)
					continue;
				if (!prefix_ok(de->d_name, names[i]))
					continue;
				memcpy(partname, de->d_name, pn + 1);
				if (path_join(part, sizeof part, disk, partname) < 0)
					continue;
				if (try_sys(part, found, foundlen)) {
					closedir(parts);
					return 1;
				}
			}
			closedir(parts);
		}
	}
	return 0;
}

static unsigned long half_ram_kb(void)
{
	FILE *f;
	char line[128];
	unsigned long kb = 0;

	f = fopen("/proc/meminfo", "r");
	if (f == NULL)
		die("open /proc/meminfo");
	while (fgets(line, sizeof line, f) != NULL) {
		if (sscanf(line, "MemTotal: %lu kB", &kb) == 1)
			break;
	}
	fclose(f);
	if (kb < 2048)
		die_msg("MemTotal is too small");
	return kb / 2;
}

static void setup_loop(const char *file, char *loopnode, size_t nlen)
{
	int ctl, n, lfd, sfd;

	ctl = open("/dev/loop-control", O_RDWR);
	if (ctl < 0) {
		if (mknod("/dev/loop-control", S_IFCHR | 0600,
			  makedev(MISC_MAJOR, LOOP_CTRL_MINOR)) < 0 && errno != EEXIST)
			die("mknod loop-control");
		ctl = open("/dev/loop-control", O_RDWR);
		if (ctl < 0)
			die("open loop-control");
	}
	n = ioctl(ctl, LOOP_CTL_GET_FREE);
	close(ctl);
	if (n < 0)
		die("LOOP_CTL_GET_FREE");
	snprintf(loopnode, nlen, "/dev/loop%d", n);
	if (access(loopnode, F_OK) != 0) {
		if (mknod(loopnode, S_IFBLK | 0600, makedev(LOOP_MAJOR, n)) < 0 &&
		    errno != EEXIST)
			die("mknod loop");
	}
	lfd = open(loopnode, O_RDWR);
	if (lfd < 0)
		die("open loop");
	sfd = open(file, O_RDONLY);
	if (sfd < 0)
		die("open root.squashfs");
	if (ioctl(lfd, LOOP_SET_FD, sfd) < 0)
		die("LOOP_SET_FD");
	close(sfd);
	close(lfd);
}

static void wipe(int dfd, dev_t rootdev)
{
	int probe;
	DIR *dir;
	struct dirent *de;

	probe = dup(dfd);
	if (probe < 0)
		return;
	dir = fdopendir(probe);
	if (dir == NULL) {
		close(probe);
		return;
	}
	while ((de = readdir(dir)) != NULL) {
		struct stat st;
		int sub;
		if (de->d_name[0] == '.' &&
		    (de->d_name[1] == 0 ||
		     (de->d_name[1] == '.' && de->d_name[2] == 0)))
			continue;
		if (fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			/* A different device is a mount we still need (/newroot). */
			if (st.st_dev != rootdev)
				continue;
			sub = openat(dirfd(dir), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
			if (sub >= 0) {
				wipe(sub, rootdev);
				close(sub);
			}
			unlinkat(dirfd(dir), de->d_name, AT_REMOVEDIR);
		} else {
			unlinkat(dirfd(dir), de->d_name, 0);
		}
	}
	closedir(dir);
}

static int self_test_label(const char *node)
{
	return label_matches(node) ? 0 : 1;
}

int main(int argc, char **argv)
{
	char medium[80];
	char loopnode[32];
	char sizeopt[64];
	struct stat st;
	int rootfd;
	unsigned long half;

	if (argc == 3 && strcmp(argv[1], "--label") == 0)
		return self_test_label(argv[2]);

	must_mkdir("/proc");
	must_mkdir("/sys");
	must_mkdir("/dev");
	must_mount("proc", "/proc", "proc", 0, NULL, "mount proc");
	must_mount("sysfs", "/sys", "sysfs", 0, NULL, "mount sys");
	must_mount("devtmpfs", "/dev", "devtmpfs", 0, NULL, "mount dev");
	console_fd = open("/dev/console", O_RDWR | O_NOCTTY);
	if (console_fd >= 0) {
		dup2(console_fd, 0);
		dup2(console_fd, 1);
		dup2(console_fd, 2);
	}

	medium[0] = 0;
	{
		time_t deadline = time(NULL) + 15;
		for (;;) {
			if (scan_once(medium, sizeof medium))
				break;
			if (time(NULL) >= deadline)
				die_msg("no disc with volume label " KANSO_LABEL);
			sleep(1);
		}
	}

	must_mkdir("/run");
	must_mkdir("/run/live");
	/* MS_MOVE only moves a mount point. This small tmpfs carries the
	 * disc, the squashfs, and the overlay upper into the new root.
	 * The writable layer is the separate tmpfs on /run/live/rw. */
	must_mount("tmpfs", "/run/live", "tmpfs", 0, "mode=755,size=1m",
		   "mount /run/live");
	must_mkdir("/run/live/medium");
	must_mkdir("/run/live/lower");
	must_mkdir("/run/live/rw");
	must_mkdir("/newroot");
	must_mount(medium, "/run/live/medium", "iso9660", MS_RDONLY, NULL, "mount disc");
	setup_loop("/run/live/medium/live/root.squashfs", loopnode, sizeof loopnode);
	must_mount(loopnode, "/run/live/lower", "squashfs", MS_RDONLY, NULL, "mount squashfs");

	half = half_ram_kb();
	snprintf(sizeopt, sizeof sizeopt, "size=%luk", half);
	must_mount("tmpfs", "/run/live/rw", "tmpfs", 0, sizeopt, "mount tmpfs");
	must_mkdir("/run/live/rw/upper");
	must_mkdir("/run/live/rw/work");
	must_mount("overlay", "/newroot", "overlay", 0,
		   "lowerdir=/run/live/lower,upperdir=/run/live/rw/upper,workdir=/run/live/rw/work",
		   "mount overlay");

	must_mkdir("/newroot/run");
	must_mkdir("/newroot/run/live");
	if (mount("/run/live", "/newroot/run/live", NULL, MS_MOVE, NULL) < 0)
		die("move /run/live");

	umount2("/proc", MNT_DETACH);
	umount2("/sys", MNT_DETACH);
	umount2("/dev", MNT_DETACH);

	if (stat("/", &st) < 0)
		die("stat /");
	rootfd = open("/", O_RDONLY | O_DIRECTORY);
	if (rootfd < 0)
		die("open /");
	wipe(rootfd, st.st_dev);
	close(rootfd);

	if (chdir("/newroot") < 0)
		die("chdir /newroot");
	if (mount(".", "/", NULL, MS_MOVE, NULL) < 0)
		die("switch root");
	if (chroot(".") < 0)
		die("chroot");
	if (chdir("/") < 0)
		die("chdir /");

	{
		char *argv_init[] = { "/sbin/init", NULL };
		char *envp[] = {
			"HOME=/",
			"TERM=linux",
			"PATH=/usr/sbin:/usr/bin:/sbin:/bin",
			NULL
		};
		execve("/sbin/init", argv_init, envp);
		die("exec /sbin/init");
	}
}
