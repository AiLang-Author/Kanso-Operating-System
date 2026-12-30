/* Load modules for PCI devices the kernel has enumerated.
 *
 * Kanso has no udev. GPU drivers are modules because their firmware lives
 * on the root filesystem. Only PCI devices are walked: USB and other bus
 * modules are not needed at boot and a hanging USB probe can block init.
 * "kanso-coldplug --watch" does the rest in the background: it walks every
 * other bus once, then loads modules for devices as they are plugged in.
 * modules.alias does the matching. A device whose alias matches more than
 * one module (GCN 1.0/1.1 is both amdgpu and radeon) loads each of them;
 * the module options decide which one binds. Each modprobe has a 30-second
 * timeout.
 *
 * A missing module or a module that fails to init does not fail the boot.
 * coldplug_prefer_kms skips a framebuffer driver when this device already
 * has a sysfs driver link. A KMS module that loaded but did not claim the
 * card still leaves the framebuffer driver to load.
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <linux/netlink.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

struct alias {
	char* pattern;
	char* module;
};

static struct alias* aliases;
static size_t naliases;
static char** loaded;
static size_t nloaded;
static char** bound;
static size_t nbound;

enum {
	KIND_OTHER = 0,
	KIND_DRM = 1,
	KIND_FBDEV = 2
};

struct dep_entry {
	char* name;
	int kind;
};

static struct dep_entry* deps;
static size_t ndeps;

static void
die_alloc(void)
{
	fprintf(stderr, "kanso-coldplug: out of memory\n");
	exit(1);
}

static int
name_ok(const char* s)
{
	int alnum = 0;
	const char* p;

	if (s == NULL || s[0] == '\0')
		return 0;
	for (p = s; *p != '\0'; p++) {
		unsigned char c = (unsigned char)*p;
		if (isalnum(c))
			alnum = 1;
		else if (c != '_' && c != '-' && c != '.')
			return 0;
	}
	return alnum;
}

static int
already(const char* name)
{
	size_t i;

	for (i = 0; i < nloaded; i++) {
		if (strcmp(loaded[i], name) == 0)
			return 1;
	}
	return 0;
}

static void
remember(const char* name)
{
	char** next = realloc(loaded, (nloaded + 1) * sizeof(*loaded));
	if (next == NULL)
		die_alloc();
	loaded = next;
	loaded[nloaded] = strdup(name);
	if (loaded[nloaded] == NULL)
		die_alloc();
	nloaded++;
}

static int
is_bound(const char* name)
{
	size_t i;

	for (i = 0; i < nbound; i++) {
		if (strcmp(bound[i], name) == 0)
			return 1;
	}
	return 0;
}

static void
mark_bound(const char* name)
{
	char** next;

	if (is_bound(name))
		return;
	next = realloc(bound, (nbound + 1) * sizeof(*bound));
	if (next == NULL)
		die_alloc();
	bound = next;
	bound[nbound] = strdup(name);
	if (bound[nbound] == NULL)
		die_alloc();
	nbound++;
}

static void
norm_modname(char* s)
{
	for (; *s != '\0'; s++) {
		if (*s == '-')
			*s = '_';
	}
}

static void
add_dep(const char* path)
{
	const char* base;
	const char* ko;
	char name[256];
	size_t nlen;
	int kind;
	struct dep_entry* next;
	size_t i;

	if (strstr(path, "/gpu/drm/") != NULL || strstr(path, "drivers/gpu/drm/") != NULL)
		kind = KIND_DRM;
	else if (strstr(path, "/video/fbdev/") != NULL
		|| strstr(path, "drivers/video/fbdev/") != NULL)
		kind = KIND_FBDEV;
	else
		return;
	base = strrchr(path, '/');
	base = base == NULL ? path : base + 1;
	ko = strstr(base, ".ko");
	if (ko == NULL || ko == base)
		return;
	nlen = (size_t)(ko - base);
	if (nlen == 0 || nlen >= sizeof(name))
		return;
	memcpy(name, base, nlen);
	name[nlen] = '\0';
	norm_modname(name);
	for (i = 0; i < ndeps; i++) {
		if (strcmp(deps[i].name, name) == 0)
			return;
	}
	next = realloc(deps, (ndeps + 1) * sizeof(*deps));
	if (next == NULL)
		die_alloc();
	deps = next;
	deps[ndeps].name = strdup(name);
	if (deps[ndeps].name == NULL)
		die_alloc();
	deps[ndeps].kind = kind;
	ndeps++;
}

static void
load_dep_file(const char* path)
{
	FILE* f;
	char tok[1024];

	if (path == NULL || path[0] == '\0')
		return;
	f = fopen(path, "r");
	if (f == NULL)
		return;
	while (fscanf(f, " %1023s", tok) == 1) {
		size_t n = strlen(tok);

		if (n > 0 && tok[n - 1] == '\\')
			continue;
		if (strstr(tok, ".ko") == NULL)
			continue;
		add_dep(tok);
	}
	fclose(f);
}

static int
module_kind(const char* module)
{
	char name[256];
	size_t i;

	if (snprintf(name, sizeof(name), "%s", module) >= (int)sizeof(name))
		return KIND_OTHER;
	norm_modname(name);
	for (i = 0; i < ndeps; i++) {
		if (strcmp(deps[i].name, name) == 0)
			return deps[i].kind;
	}
	return KIND_OTHER;
}

static void
add_alias(const char* pattern, const char* module)
{
	struct alias* next;

	if (!name_ok(module))
		return;
	next = realloc(aliases, (naliases + 1) * sizeof(*aliases));
	if (next == NULL)
		die_alloc();
	aliases = next;
	aliases[naliases].pattern = strdup(pattern);
	aliases[naliases].module = strdup(module);
	if (aliases[naliases].pattern == NULL || aliases[naliases].module == NULL)
		die_alloc();
	naliases++;
}

static void
load_alias_file(const char* path)
{
	FILE* f = fopen(path, "r");
	char line[8192];

	if (f == NULL) {
		fprintf(stderr, "kanso-coldplug: no %s\n", path);
		return;
	}
	while (fgets(line, sizeof(line), f) != NULL) {
		char* kind;
		char* pattern;
		char* module;
		char* save = NULL;
		size_t len = strlen(line);

		if (len + 1 >= sizeof(line) && line[len - 1] != '\n') {
			int c;
			while ((c = fgetc(f)) != EOF && c != '\n')
				;
			continue;
		}
		kind = strtok_r(line, " \t\r\n", &save);
		pattern = strtok_r(NULL, " \t\r\n", &save);
		module = strtok_r(NULL, " \t\r\n", &save);
		if (kind == NULL || strcmp(kind, "alias") != 0)
			continue;
		if (pattern == NULL || module == NULL)
			continue;
		if (strtok_r(NULL, " \t\r\n", &save) != NULL)
			continue;
		add_alias(pattern, module);
	}
	fclose(f);
}

static int
run_modprobe(const char* modprobe, const char* module)
{
	pid_t pid = fork();
	int status;
	int elapsed;

	if (pid < 0) {
		fprintf(stderr, "kanso-coldplug: fork failed\n");
		return -1;
	}
	if (pid == 0) {
		execl(modprobe, modprobe, module, (char*)NULL);
		_exit(127);
	}
	for (elapsed = 0; elapsed < 30; elapsed++) {
		pid_t r = waitpid(pid, &status, WNOHANG);
		if (r < 0)
			return -1;
		if (r > 0) {
			if (WIFSIGNALED(status)) {
				fprintf(stderr, "kanso-coldplug: modprobe %s killed by signal %d\n",
					module, WTERMSIG(status));
				fflush(stderr);
				return -1;
			}
			if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
				fprintf(stderr, "kanso-coldplug: modprobe %s failed exit %d\n",
					module, WEXITSTATUS(status));
				fflush(stderr);
				return -1;
			}
			printf("kanso-coldplug: %s\n", module);
			fflush(stdout);
			return 0;
		}
		sleep(1);
	}
	fprintf(stderr, "kanso-coldplug: modprobe %s timed out, killing\n", module);
	fflush(stderr);
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return -1;
}

/* Try a module once. 1 if it is bound, 0 if this attempt failed or an
 * earlier attempt failed. A failure is still remembered, so a missing
 * module does not get probed again and still counts in the summary.
 */
static int
ensure_loaded(const char* modprobe, const char* module)
{
	if (is_bound(module))
		return 1;
	if (already(module))
		return 0;
	remember(module);
	if (run_modprobe(modprobe, module) == 0) {
		mark_bound(module);
		return 1;
	}
	return 0;
}

/* The kernel creates <device>/driver only after a probe claims the card.
 * modprobe exiting 0 is not that claim: amdgpu's alias
 * pci:v00001002d*sv*sd*bc03sc00i00* matches every ATI VGA, and nouveau's
 * pci:v000010DEd* matches every NVIDIA VGA.
 */
static int
device_has_driver(const char* devdir)
{
	char path[4096];
	int n;

	if (devdir == NULL || devdir[0] == '\0')
		return 0;
	n = snprintf(path, sizeof(path), "%s/driver", devdir);
	if (n < 0 || (size_t)n >= sizeof(path))
		return 0;
	return access(path, F_OK) == 0;
}

static void
note_device(const char* devdir, const char* modalias)
{
	if (devdir != NULL && devdir[0] != '\0')
		setenv("KANSO_DEVICE", devdir, 1);
	if (modalias != NULL && modalias[0] != '\0')
		setenv("KANSO_MODALIAS", modalias, 1);
}

/* coldplug_prefer_kms: two passes over the same device.
 * Pass 0 loads every match that is not a framebuffer driver
 * (kernel/drivers/video/fbdev/ in modules.dep). Pass 1 loads the
 * framebuffer matches only when this device has no driver link.
 * amdgpu and radeon are both drm, so both still load. A drm probe
 * that does not claim the card falls through to the framebuffer
 * driver so the card still has a picture. No modules.dep entry means
 * KIND_OTHER: every match loads, which is what the GCN test relies on.
 */
static void
coldplug_prefer_kms(const char* modprobe, const char* devdir,
	const char* modalias, int pass)
{
	size_t i;

	note_device(devdir, modalias);
	if (pass == 0) {
		for (i = 0; i < naliases; i++) {
			if (fnmatch(aliases[i].pattern, modalias, 0) != 0)
				continue;
			if (module_kind(aliases[i].module) == KIND_FBDEV)
				continue;
			ensure_loaded(modprobe, aliases[i].module);
		}
		return;
	}
	if (device_has_driver(devdir))
		return;
	for (i = 0; i < naliases; i++) {
		if (fnmatch(aliases[i].pattern, modalias, 0) != 0)
			continue;
		if (module_kind(aliases[i].module) != KIND_FBDEV)
			continue;
		ensure_loaded(modprobe, aliases[i].module);
	}
}

static void
read_modalias(const char* modprobe, const char* path, int pass)
{
	FILE* f = fopen(path, "r");
	char buf[1024];
	size_t n;

	if (f == NULL)
		return;
	if (fgets(buf, sizeof(buf), f) == NULL) {
		fclose(f);
		return;
	}
	fclose(f);
	n = strlen(buf);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
		buf[n - 1] = '\0';
		n--;
	}
	if (n == 0 || n + 1 >= sizeof(buf))
		return;
	{
		char devdir[4096];
		const char* slash = strrchr(path, '/');
		size_t dlen;

		devdir[0] = '\0';
		if (slash != NULL && slash != path) {
			dlen = (size_t)(slash - path);
			if (dlen + 1 <= sizeof(devdir)) {
				memcpy(devdir, path, dlen);
				devdir[dlen] = '\0';
			}
		}
		coldplug_prefer_kms(modprobe, devdir, buf, pass);
	}
}

static void
walk_bus(const char* modprobe, const char* devices, int pass)
{
	DIR* dir = opendir(devices);
	struct dirent* ent;

	if (dir == NULL)
		return;
	while ((ent = readdir(dir)) != NULL) {
		char path[4096];
		int n;

		if (ent->d_name[0] == '.')
			continue;
		n = snprintf(path, sizeof(path), "%s/%s/modalias", devices, ent->d_name);
		if (n < 0 || (size_t)n >= sizeof(path))
			continue;
		read_modalias(modprobe, path, pass);
	}
	closedir(dir);
}

static void
walk_sys(const char* modprobe, const char* sysfs, int pass)
{
	char devices[4096];
	int n;

	n = snprintf(devices, sizeof(devices), "%s/bus/pci/devices", sysfs);
	if (n < 0 || (size_t)n >= sizeof(devices))
		return;
	walk_bus(modprobe, devices, pass);
}

/* Every bus but PCI. Loading one module can add devices, such as an I2C
 * controller with a touchpad behind it. Those arrive as uevents, so the
 * socket has to be open before this walk.
 */
static void
walk_other_buses(const char* modprobe, const char* sysfs)
{
	char buses[4096];
	DIR* dir;
	struct dirent* ent;
	int n;

	n = snprintf(buses, sizeof(buses), "%s/bus", sysfs);
	if (n < 0 || (size_t)n >= sizeof(buses))
		return;
	dir = opendir(buses);
	if (dir == NULL)
		return;
	while ((ent = readdir(dir)) != NULL) {
		char devices[4096 + 300];

		if (ent->d_name[0] == '.' || strcmp(ent->d_name, "pci") == 0)
			continue;
		n = snprintf(devices, sizeof(devices), "%s/%s/devices", buses,
			ent->d_name);
		if (n < 0 || (size_t)n >= sizeof(devices))
			continue;
		walk_bus(modprobe, devices, 0);
	}
	closedir(dir);
}

static int
open_uevents(void)
{
	struct sockaddr_nl addr;
	int size = 1024 * 1024;
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &size, sizeof(size));
	memset(&addr, 0, sizeof(addr));
	addr.nl_family = AF_NETLINK;
	addr.nl_groups = 1;
	if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

/* Dev_GiveSession in PID 1 hands these nodes to the account at sign-in. A
 * device that turns up later stays root's, so nothing can play through it: a
 * USB headset, or an Intel sound card that waits up to a minute for the
 * graphics driver. The names match Dev_GiveSession's list. PID 1 empties
 * active-uid before it takes the nodes back at sign-out.
 */
static void
give_to_session(const char* devname)
{
	const char* uidfile = getenv("KANSO_ACTIVE_UID");
	const char* devroot = getenv("KANSO_DEV");
	char path[512];
	struct stat st;
	long uid = 0;
	FILE* f;

	if (strstr(devname, "..") != NULL)
		return;
	if (strncmp(devname, "snd/", 4) != 0
		&& strncmp(devname, "dri/renderD", 11) != 0
		&& strncmp(devname, "video", 5) != 0
		&& strncmp(devname, "media", 5) != 0
		&& strcmp(devname, "kvm") != 0)
		return;
	f = fopen(uidfile != NULL ? uidfile : "/run/kanso/active-uid", "r");
	if (f == NULL)
		return;
	if (fscanf(f, "%ld", &uid) != 1)
		uid = 0;
	fclose(f);
	if (uid <= 0)
		return;
	if (snprintf(path, sizeof(path), "%s/%s",
		devroot != NULL ? devroot : "/dev", devname) >= (int)sizeof(path))
		return;
	if (lstat(path, &st) != 0 || !S_ISCHR(st.st_mode))
		return;
	if (chown(path, (uid_t)uid, (gid_t)uid) != 0 || chmod(path, 0600) != 0) {
		fprintf(stderr, "kanso-coldplug: %s not given, errno %d\n", path, errno);
		return;
	}
	printf("kanso-coldplug: %s to uid %ld\n", path, uid);
	fflush(stdout);
}

/* A uevent is "action@path", then KEY=value strings, each ended by a NUL. */
static void
handle_uevent(const char* modprobe, const char* sysfs, const char* buf,
	size_t len)
{
	const char* devpath = NULL;
	const char* modalias = NULL;
	const char* devname = NULL;
	int add = 0;
	size_t at = 0;
	char devdir[4096];

	while (at < len) {
		const char* s = buf + at;

		if (strcmp(s, "ACTION=add") == 0)
			add = 1;
		else if (strncmp(s, "DEVPATH=", 8) == 0)
			devpath = s + 8;
		else if (strncmp(s, "DEVNAME=", 8) == 0)
			devname = s + 8;
		else if (strncmp(s, "MODALIAS=", 9) == 0)
			modalias = s + 9;
		at += strlen(s) + 1;
	}
	if (add && devname != NULL)
		give_to_session(devname);
	if (!add || devpath == NULL || modalias == NULL || modalias[0] == '\0')
		return;
	if (snprintf(devdir, sizeof(devdir), "%s%s", sysfs, devpath)
		>= (int)sizeof(devdir))
		return;
	coldplug_prefer_kms(modprobe, devdir, modalias, 0);
}

static int
watch(const char* modprobe, const char* sysfs)
{
	static char buf[16384];
	int fd = open_uevents();

	if (fd < 0)
		fprintf(stderr, "kanso-coldplug: no uevents, errno %d\n", errno);
	walk_other_buses(modprobe, sysfs);
	printf("kanso-coldplug: watching, %zu modules\n", nloaded);
	fflush(stdout);
	if (fd < 0)
		return 1;
	for (;;) {
		struct sockaddr_nl from;
		socklen_t fromlen = sizeof(from);
		ssize_t n = recvfrom(fd, buf, sizeof(buf) - 1, 0,
			(struct sockaddr*)&from, &fromlen);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			/* Events were dropped. Look at every device again. */
			if (errno == ENOBUFS) {
				walk_other_buses(modprobe, sysfs);
				continue;
			}
			return 1;
		}
		/* Only the kernel sends from port 0. */
		if (from.nl_pid != 0)
			continue;
		buf[n] = '\0';
		handle_uevent(modprobe, sysfs, buf, (size_t)n);
	}
}

static const char*
modprobe_path(void)
{
	const char* env = getenv("KANSO_MODPROBE");
	static const char* fallback[] = {
		"/sbin/modprobe",
		"/usr/sbin/modprobe",
		"/bin/modprobe",
		NULL
	};
	size_t i;

	if (env != NULL && env[0] != '\0')
		return env;
	for (i = 0; fallback[i] != NULL; i++) {
		if (access(fallback[i], X_OK) == 0)
			return fallback[i];
	}
	return "/sbin/modprobe";
}

static void
alias_path(char* out, size_t outlen)
{
	const char* env = getenv("KANSO_MODULES_ALIAS");
	struct utsname u;

	if (env != NULL && env[0] != '\0') {
		snprintf(out, outlen, "%s", env);
		return;
	}
	if (uname(&u) != 0) {
		snprintf(out, outlen, "/lib/modules/modules.alias");
		return;
	}
	snprintf(out, outlen, "/lib/modules/%s/modules.alias", u.release);
}

static void
dep_path(char* out, size_t outlen, const char* aliasfile)
{
	const char* env = getenv("KANSO_MODULES_DEP");
	const char* slash;
	size_t dirlen;

	if (env != NULL && env[0] != '\0') {
		snprintf(out, outlen, "%s", env);
		return;
	}
	slash = strrchr(aliasfile, '/');
	if (slash == NULL) {
		snprintf(out, outlen, "modules.dep");
		return;
	}
	dirlen = (size_t)(slash - aliasfile);
	if (dirlen + strlen("/modules.dep") + 1 > outlen) {
		snprintf(out, outlen, "modules.dep");
		return;
	}
	memcpy(out, aliasfile, dirlen);
	memcpy(out + dirlen, "/modules.dep", strlen("/modules.dep") + 1);
}

int
main(int argc, char** argv)
{
	const char* sysfs = getenv("KANSO_SYSFS");
	char aliasfile[4096];
	char depfile[4096];
	const char* modprobe;

	if (sysfs == NULL || sysfs[0] == '\0')
		sysfs = "/sys";
	alias_path(aliasfile, sizeof(aliasfile));
	dep_path(depfile, sizeof(depfile), aliasfile);
	modprobe = modprobe_path();
	load_alias_file(aliasfile);
	load_dep_file(depfile);
	if (argc > 1 && strcmp(argv[1], "--walk-others") == 0) {
		walk_other_buses(modprobe, sysfs);
		printf("kanso-coldplug: %zu modules\n", nloaded);
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "--watch") == 0)
		return watch(modprobe, sysfs);
	walk_sys(modprobe, sysfs, 0);
	walk_sys(modprobe, sysfs, 1);
	printf("kanso-coldplug: %zu modules\n", nloaded);
	fflush(stdout);
	return 0;
}
