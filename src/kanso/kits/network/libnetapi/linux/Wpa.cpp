#include "linux/Wpa.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>


namespace kanso {

static std::string
ControlDirectory()
{
	const char* override = getenv("KANSO_WPA_CTRL_DIR");
	if (override != NULL && override[0] != '\0')
		return override;
	return "/var/run/wpa_supplicant";
}


static std::string
ControlPath(const char* name)
{
	return ControlDirectory() + "/" + (name == NULL ? "" : name);
}


bool
SysfsWireless(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	std::string wireless = std::string("/sys/class/net/") + name + "/wireless";
	std::string phy = std::string("/sys/class/net/") + name + "/phy80211";
	return access(wireless.c_str(), F_OK) == 0 || access(phy.c_str(), F_OK) == 0;
}


bool
WpaControlPresent(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	return access(ControlPath(name).c_str(), F_OK) == 0;
}


bool
IsWirelessName(const char* name)
{
	if (SysfsWireless(name))
		return true;
	/* A control socket counts only when the test (or an admin) pointed
	   the directory somewhere other than the live supplicant path.
	   That keeps a stray name from being treated as a phy, and it keeps
	   tests off /var/run/wpa_supplicant. */
	const char* override = getenv("KANSO_WPA_CTRL_DIR");
	if (override == NULL || override[0] == '\0')
		return false;
	return WpaControlPresent(name);
}


status_t
WpaCommand(const char* name, const char* command, std::string& reply)
{
	reply.clear();
	if (name == NULL || command == NULL)
		return B_BAD_VALUE;

	std::string remotePath = ControlPath(name);
	if (access(remotePath.c_str(), F_OK) != 0)
		return B_ENTRY_NOT_FOUND;

	int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);

	std::string ctrlDir = ControlDirectory();
	std::string localDir = access(ctrlDir.c_str(), W_OK) == 0 ? ctrlDir : "/tmp";
	std::string localPath = localDir + "/.kanso-wpa-"
		+ std::to_string(getpid()) + "-" + std::to_string(fd);
	sockaddr_un local;
	memset(&local, 0, sizeof(local));
	local.sun_family = AF_UNIX;
	if (localPath.size() >= sizeof(local.sun_path)) {
		close(fd);
		return B_NAME_TOO_LONG;
	}
	memcpy(local.sun_path, localPath.c_str(), localPath.size() + 1);
	unlink(local.sun_path);
	if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
		int error = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}

	sockaddr_un remote;
	memset(&remote, 0, sizeof(remote));
	remote.sun_family = AF_UNIX;
	memcpy(remote.sun_path, remotePath.c_str(), remotePath.size() + 1);

	size_t length = strlen(command);
	ssize_t sent = sendto(fd, command, length, 0,
		reinterpret_cast<sockaddr*>(&remote), sizeof(remote));
	if (sent < 0) {
		int error = errno;
		unlink(local.sun_path);
		close(fd);
		if (error == ENOENT)
			return B_ENTRY_NOT_FOUND;
		return B_FROM_POSIX_ERROR(error);
	}

	pollfd pfd;
	pfd.fd = fd;
	pfd.events = POLLIN;
	int waited = poll(&pfd, 1, 2000);
	if (waited < 0) {
		int error = errno;
		unlink(local.sun_path);
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}
	if (waited == 0) {
		unlink(local.sun_path);
		close(fd);
		return B_TIMED_OUT;
	}

	char buffer[8192];
	ssize_t got = recv(fd, buffer, sizeof(buffer) - 1, 0);
	int error = errno;
	unlink(local.sun_path);
	close(fd);
	if (got < 0)
		return B_FROM_POSIX_ERROR(error);
	buffer[got] = '\0';
	reply.assign(buffer, got);
	while (!reply.empty()
		&& (reply.back() == '\n' || reply.back() == '\r')) {
		reply.pop_back();
	}
	if (reply.compare(0, 4, "FAIL") == 0)
		return B_ERROR;
	return B_OK;
}

} // namespace kanso
