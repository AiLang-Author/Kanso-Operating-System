#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "Identity.h"

#include "ServiceFd.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace kanso {
namespace camera {

namespace {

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
	ssize_t n = readlink(link, buf, sizeof(buf) - 1);
	if (n > 0) {
		buf[n] = '\0';
		if (buf[0] == '/' && strstr(buf, " (deleted)") == nullptr) {
			*path = buf;
			return true;
		}
	}
	// The camera runs as the account. That account cannot read another
	// process's exe symlink. argv[0] is the path it was exec'd from, and
	// cmdline is readable. FileTree still decides the grant from the
	// real exe.
	snprintf(link, sizeof(link), "/proc/%d/cmdline", static_cast<int>(pid));
	int fd = open(link, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return false;
	buf[n] = '\0';
	if (buf[0] != '/')
		return false;
	*path = buf;
	return true;
}

// The executable behind a pidfd, for the log and the stream key. Empty
// when the handle does not name a live path. The grant is FileTree's.
void
subject_exe(int pidfd, std::string* path)
{
	path->clear();
	pid_t pid = 0;
	if (!pid_from_pidfd(pidfd, &pid))
		return;
	exe_path(pid, path);
}


// FileTree's \0kanso/filetree, stream socket, one request per connection.
int
dial_filetree()
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct timeval tv = {5, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	static const char kName[] = "kanso/filetree";
	memcpy(addr.sun_path + 1, kName, sizeof(kName) - 1);
	socklen_t len = static_cast<socklen_t>(
		offsetof(struct sockaddr_un, sun_path) + 1 + sizeof(kName) - 1);
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

// The request line with one or two pidfds on its first byte.
bool
send_capcheck(int fd, const int* fds, int count)
{
	static const char kLine[] = "CAPCHECK device camera capture\n";
	struct iovec iov;
	iov.iov_base = const_cast<char*>(kLine);
	iov.iov_len = sizeof(kLine) - 1;
	alignas(struct cmsghdr) char control[CMSG_SPACE(2 * sizeof(int))];
	memset(control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = CMSG_SPACE(static_cast<size_t>(count) * sizeof(int));
	struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(static_cast<size_t>(count) * sizeof(int));
	memcpy(CMSG_DATA(cm), fds, static_cast<size_t>(count) * sizeof(int));
	ssize_t n;
	do {
		n = sendmsg(fd, &msg, MSG_NOSIGNAL);
	} while (n < 0 && errno == EINTR);
	return n == static_cast<ssize_t>(iov.iov_len);
}

// One reply line, without its newline. False on a timeout or a close.
bool
read_reply(int fd, std::string* line)
{
	line->clear();
	char c = 0;
	while (line->size() < 256) {
		ssize_t n = recv(fd, &c, 1, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		if (c == '\n')
			return true;
		line->push_back(c);
	}
	return false;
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
	// Root may connect. LIST uses that, and so does the test tool. OPEN
	// still asks CAPCHECK, which does not treat uid 0 as the subject.
	out->uid = cred.uid;
	out->list_allowed = true;
	pid_t pid = 0;
	if (pid_from_pidfd(peer, &pid)) {
		out->pid = pid;
		exe_path(pid, &out->exe);
	}
	*pidfd = peer;
	return true;
}

bool
capcheck(int peer_pidfd, int consumer_pidfd, std::string* principal,
	const char** why)
{
	principal->clear();
	*why = "not granted";
	if (peer_pidfd < 0) {
		*why = "no peer handle";
		return false;
	}
	int subject = consumer_pidfd >= 0 ? consumer_pidfd : peer_pidfd;
	subject_exe(subject, principal);
	int fds[2] = {peer_pidfd, consumer_pidfd};
	int count = consumer_pidfd >= 0 ? 2 : 1;
	int fd = dial_filetree();
	if (fd < 0)
		return false;
	std::string reply;
	bool sent = send_capcheck(fd, fds, count);
	bool got = sent && read_reply(fd, &reply);
	close(fd);
	if (!got)
		return false;
	return reply == "OK";
}

bool
recheck_peer(int pidfd, int consumer_pidfd, const char** why)
{
	std::string principal;
	return capcheck(pidfd, consumer_pidfd, &principal, why);
}

}  // namespace camera
}  // namespace kanso
