#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "Identity.h"

#include "ServiceFd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pidfd_compat.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace kanso {
namespace camera {

namespace {

bool
pid_alive(int pidfd)
{
	if (pidfd < 0)
		return false;
	return pidfd_send_signal(pidfd, 0, nullptr, 0) == 0;
}

bool
read_all(const char* path, char* buf, size_t cap, size_t* out)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	size_t used = 0;
	while (used + 1 < cap) {
		ssize_t n = read(fd, buf + used, cap - 1 - used);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		used += static_cast<size_t>(n);
	}
	close(fd);
	buf[used] = '\0';
	*out = used;
	return true;
}

bool
pid_from_pidfd(int pidfd, pid_t* pid)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", pidfd);
	char buf[512];
	size_t n = 0;
	if (!read_all(path, buf, sizeof(buf), &n))
		return false;
	const char* line = buf;
	while (line != nullptr && *line != '\0') {
		if (strncmp(line, "Pid:", 4) == 0) {
			const char* p = line + 4;
			while (*p == ' ' || *p == '\t')
				p++;
			char* end = nullptr;
			long value = strtol(p, &end, 10);
			if (end == p || value <= 0)
				return false;
			*pid = static_cast<pid_t>(value);
			return true;
		}
		line = strchr(line, '\n');
		if (line != nullptr)
			line++;
	}
	return false;
}

bool
exe_path(pid_t pid, std::string* path)
{
	char link[64];
	snprintf(link, sizeof(link), "/proc/%d/exe", static_cast<int>(pid));
	char buf[512];
	ssize_t n = readlink(link, buf, sizeof(buf));
	if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf))
		return false;
	buf[n] = '\0';
	if (strstr(buf, " (deleted)") != nullptr)
		return false;
	if (buf[0] != '/')
		return false;
	*path = buf;
	return true;
}

// fstat of /proc/<pid>/exe is the inode the process is running, not a
// path that could be swapped after the check.
bool
exe_is_root_owned(pid_t pid)
{
	char link[64];
	snprintf(link, sizeof(link), "/proc/%d/exe", static_cast<int>(pid));
	int fd = open(link, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	int rc = fstat(fd, &st);
	close(fd);
	if (rc != 0)
		return false;
	if (!S_ISREG(st.st_mode))
		return false;
	if (st.st_uid != 0)
		return false;
	if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0)
		return false;
	return true;
}

std::string
basename_of(const std::string& path)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos)
		return path;
	return path.substr(slash + 1);
}

// Stands in for Cap_Check until a root service can ask the VFS.
// The path is the catalog program path, not the basename. The test
// client is not a catalog app. The CodyCam row in
// VFS_Schema_SeedCapabilities is the same decision for a new database.
struct OpenGrant {
	const char* path;
	const char* principal;
};

const OpenGrant kOpenGrants[] = {
	{"/usr/lib/iceweasel/iceweasel", "iceweasel"},
	{"/usr/bin/CodyCam", "CodyCam"},
	{"/tmp/kanso-camera-test", "kanso-camera-test"},
};

void
set_principal(PeerIdentity* out)
{
	out->list_allowed = true;
	out->open_allowed = false;
	out->principal = basename_of(out->exe);
	for (const OpenGrant& grant : kOpenGrants) {
		if (out->exe == grant.path) {
			out->principal = grant.principal;
			out->open_allowed = true;
			return;
		}
	}
}

bool
cgroup_line(pid_t pid, std::string* path)
{
	char file[64];
	snprintf(file, sizeof(file), "/proc/%d/cgroup", static_cast<int>(pid));
	char buf[1024];
	size_t n = 0;
	if (!read_all(file, buf, sizeof(buf), &n))
		return false;
	const char* line = buf;
	while (*line != '\0') {
		const char* end = strchr(line, '\n');
		size_t len = end == nullptr ? strlen(line)
			: static_cast<size_t>(end - line);
		if (len >= 3 && memcmp(line, "0::", 3) == 0) {
			*path = std::string(line + 3, len - 3);
			return true;
		}
		if (end == nullptr)
			break;
		line = end + 1;
	}
	return false;
}

bool
has_session(const std::string& cgroup, uid_t uid)
{
	char prefix[64];
	snprintf(prefix, sizeof(prefix), "/kanso/session-%u",
		static_cast<unsigned>(uid));
	size_t n = strlen(prefix);
	if (cgroup.size() < n || memcmp(cgroup.data(), prefix, n) != 0)
		return false;
	return cgroup.size() == n || cgroup[n] == '/';
}

bool
has_jail(const std::string& cgroup)
{
	if (cgroup.size() < 7 || memcmp(cgroup.data(), "/kanso/", 7) != 0)
		return false;
	size_t pos = 1;
	while (pos < cgroup.size()) {
		size_t slash = cgroup.find('/', pos);
		size_t len = slash == std::string::npos ? cgroup.size() - pos
			: slash - pos;
		if (len >= 4 && memcmp(cgroup.data() + pos, "jail", 4) == 0
			&& (len == 4 || cgroup[pos + 4] == '-'))
			return true;
		if (slash == std::string::npos)
			break;
		pos = slash + 1;
	}
	return false;
}

bool
cgroup_is_root_owned(const std::string& cgroup)
{
	if (cgroup.empty() || cgroup[0] != '/' || cgroup.find("..") != std::string::npos)
		return false;
	std::string full = std::string("/sys/fs/cgroup") + cgroup;
	struct stat st;
	if (stat(full.c_str(), &st) != 0)
		return false;
	if (!S_ISDIR(st.st_mode))
		return false;
	if (st.st_uid != 0 || st.st_gid != 0)
		return false;
	if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0)
		return false;
	return true;
}

// uid 0 skips the cgroup check. That is the camera service and the test
// tool. It must not become how a Media Kit node gets the camera: a node
// that runs in an app's team is that app's pid, and this shortcut does
// not grant it. A session peer has to be in its own session cgroup or a
// root-owned jail.
bool
cgroup_ok(uid_t uid, pid_t pid, const char** why)
{
	if (uid == 0)
		return true;
	std::string path;
	if (!cgroup_line(pid, &path)) {
		*why = "cgroup unreadable";
		return false;
	}
	if (!has_session(path, uid) && !has_jail(path)) {
		*why = "not in a session cgroup";
		return false;
	}
	if (!cgroup_is_root_owned(path)) {
		*why = "cgroup is not root-owned";
		return false;
	}
	return true;
}

bool
fill_identity(int pidfd, uid_t uid, PeerIdentity* out, const char** why)
{
	pid_t pid = 0;
	if (!pid_from_pidfd(pidfd, &pid)) {
		*why = "no peer pid";
		return false;
	}
	if (!exe_path(pid, &out->exe) || !exe_is_root_owned(pid)) {
		*why = "executable is not a root-owned binary";
		return false;
	}
	if (!cgroup_ok(uid, pid, why))
		return false;
	if (!pid_alive(pidfd)) {
		*why = "peer exited";
		return false;
	}
	out->uid = uid;
	out->pid = pid;
	set_principal(out);
	return true;
}

}  // namespace

bool
identify_peer(int conn, int* pidfd, PeerIdentity* out, const char** why)
{
	*pidfd = -1;
	*out = PeerIdentity();
	*why = "peer refused";
	int peer = -1;
	if (kanso::media::service_peer_session(conn, &peer) != 0 || peer < 0) {
		*why = "peer is not the session";
		return false;
	}
	struct ucred cred;
	socklen_t len = sizeof(cred);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
		close(peer);
		*why = "no peer credentials";
		return false;
	}
	if (!fill_identity(peer, cred.uid, out, why)) {
		close(peer);
		return false;
	}
	*pidfd = peer;
	return true;
}

bool
recheck_peer(int pidfd, const PeerIdentity& expected, const char** why)
{
	*why = "peer refused";
	PeerIdentity now;
	if (!fill_identity(pidfd, expected.uid, &now, why))
		return false;
	if (!now.open_allowed || now.principal != expected.principal) {
		*why = "not granted";
		return false;
	}
	return true;
}

}  // namespace camera
}  // namespace kanso
