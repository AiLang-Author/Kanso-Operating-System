#include "Power.h"

#include "../../servers/registrar/InitControl.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


static void
set_error(char* error, size_t errorLen, const char* text)
{
	if (error == NULL || errorLen == 0)
		return;
	if (text == NULL)
		text = "";
	snprintf(error, errorLen, "%s", text);
}


static bool
read_file(const char* path, char* buf, size_t len)
{
	if (buf == NULL || len == 0)
		return false;
	buf[0] = '\0';
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return false;
	ssize_t n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return false;
	buf[n] = '\0';
	return true;
}


static bool
state_has(const char* word)
{
	char buf[128];
	if (!read_file("/sys/power/state", buf, sizeof(buf)))
		return false;
	size_t wordLen = strlen(word);
	const char* at = buf;
	while (*at != '\0') {
		while (*at == ' ' || *at == '\n' || *at == '\t')
			at++;
		if (strncmp(at, word, wordLen) == 0) {
			char end = at[wordLen];
			if (end == '\0' || end == ' ' || end == '\n' || end == '\t')
				return true;
		}
		while (*at != '\0' && *at != ' ' && *at != '\n' && *at != '\t')
			at++;
	}
	return false;
}


static long
meminfo_kb(const char* key)
{
	char buf[2048];
	if (!read_file("/proc/meminfo", buf, sizeof(buf)))
		return -1;
	size_t keyLen = strlen(key);
	const char* line = buf;
	while (*line != '\0') {
		if (strncmp(line, key, keyLen) == 0 && line[keyLen] == ':') {
			return strtol(line + keyLen + 1, NULL, 10);
		}
		const char* nl = strchr(line, '\n');
		if (nl == NULL)
			break;
		line = nl + 1;
	}
	return -1;
}


status_t
DeskbarPower(bool reboot, char* error, size_t errorLen)
{
	return kanso_ask_init(reboot, error, errorLen);
}


status_t
DeskbarCanSleep(bool hibernate, char* error, size_t errorLen)
{
	set_error(error, errorLen, "");
	const char* state = hibernate ? "disk" : "mem";
	if (!state_has(state)) {
		set_error(error, errorLen, hibernate
			? "This computer cannot hibernate."
			: "This computer cannot suspend.");
		return B_NOT_SUPPORTED;
	}
	if (!hibernate)
		return B_OK;

	long swapKb = meminfo_kb("SwapTotal");
	long memKb = meminfo_kb("MemTotal");
	if (swapKb <= 0) {
		set_error(error, errorLen,
			"Hibernate writes the session to disk and needs swap at least as large as memory. This computer has no swap.");
		return B_NOT_SUPPORTED;
	}
	if (memKb > 0 && swapKb < memKb) {
		set_error(error, errorLen,
			"Swap is smaller than memory, so hibernate cannot store the session.");
		return B_NOT_SUPPORTED;
	}
	return B_OK;
}


static void
write_enabled(const char* path)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0)
		return;
	ssize_t n = write(fd, "enabled", 7);
	(void)n;
	close(fd);
}


static void
arm_wakeup(const char* dir, int depth)
{
	if (dir == NULL || depth > 6)
		return;
	DIR* handle = opendir(dir);
	if (handle == NULL)
		return;

	char path[512];
	snprintf(path, sizeof(path), "%s/power/wakeup", dir);
	write_enabled(path);

	struct dirent* ent;
	while ((ent = readdir(handle)) != NULL) {
		if (ent->d_name[0] == '.')
			continue;
		if (strcmp(ent->d_name, "subsystem") == 0
			|| strcmp(ent->d_name, "driver") == 0
			|| strcmp(ent->d_name, "firmware") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
		arm_wakeup(path, depth + 1);
	}
	closedir(handle);
}


static void
arm_wake_sources()
{
	arm_wakeup("/sys/class/input", 0);
	arm_wakeup("/sys/bus/usb/devices", 0);
	arm_wakeup("/sys/devices/platform/i8042", 0);
}


// Sends one line to PID 1's control socket. True when PID 1 answers OK.
static bool
ask_init(const char* cmd)
{
	struct sockaddr_un address;
	socklen_t length = kanso_init_control_address(&address);
	if (length == 0)
		return false;

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;

	if (connect(fd, (struct sockaddr*)&address, length) < 0) {
		close(fd);
		return false;
	}

	send(fd, cmd, strlen(cmd), MSG_NOSIGNAL);

	struct pollfd pfd;
	pfd.fd = fd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	bool ok = false;
	int ready = poll(&pfd, 1, 3000);
	if (ready > 0) {
		char reply[64];
		ssize_t n = recv(fd, reply, sizeof(reply) - 1, 0);
		ok = n >= 2 && reply[0] == 'O' && reply[1] == 'K';
	}
	close(fd);
	return ok;
}


status_t
DeskbarSwitchUser(char* error, size_t errorLen)
{
	if (ask_init("SWITCH\n")) {
		set_error(error, errorLen, "");
		return B_OK;
	}
	set_error(error, errorLen,
		"Switch user did not start. The system did not answer.");
	return B_ERROR;
}


status_t
DeskbarSignOut(char* error, size_t errorLen)
{
	if (ask_init("SIGNOUT\n")) {
		set_error(error, errorLen, "");
		return B_OK;
	}
	set_error(error, errorLen,
		"Sign out did not start. The system did not answer.");
	return B_ERROR;
}


status_t
DeskbarSleep(bool hibernate, char* error, size_t errorLen)
{
	status_t ready = DeskbarCanSleep(hibernate, error, errorLen);
	if (ready != B_OK)
		return ready;

	// The guest is frozen while suspended. A key or the mouse has to be
	// a wakeup source before that, or the click never reaches the kernel.
	if (!hibernate)
		arm_wake_sources();

	// PID 1 moves the console to the lock, suspends, and shows the lock
	// on wake. The session's uid has no write access to /sys/power.
	if (!hibernate && ask_init("SUSPEND\n")) {
		set_error(error, errorLen, "");
		return B_OK;
	}

	ask_init("LOCK\n");

	const char* state = hibernate ? "disk" : "mem";
	int fd = open("/sys/power/state", O_WRONLY);
	if (fd < 0) {
		set_error(error, errorLen, strerror(errno));
		return B_NOT_ALLOWED;
	}
	ssize_t n = write(fd, state, strlen(state));
	int err = errno;
	close(fd);
	if (n < 0) {
		set_error(error, errorLen, strerror(err));
		return B_ERROR;
	}
	set_error(error, errorLen, "");
	return B_OK;
}
