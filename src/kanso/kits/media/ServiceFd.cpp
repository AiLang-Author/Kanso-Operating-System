#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "ServiceFd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif

namespace kanso {
namespace media {

namespace {

socklen_t
abstract_address(sockaddr_un* addr, const char* name, bool system)
{
	memset(addr, 0, sizeof(*addr));
	addr->sun_family = AF_UNIX;
	char path[96];
	int n;
	if (system)
		n = snprintf(path, sizeof(path), "kanso/system/service/%s", name);
	else
		n = snprintf(path, sizeof(path), "kanso/%u/service/%s",
			static_cast<unsigned>(geteuid()), name);
	if (n <= 0 || static_cast<size_t>(n) >= sizeof(addr->sun_path) - 1)
		return 0;
	memcpy(addr->sun_path + 1, path, static_cast<size_t>(n));
	return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1
		+ static_cast<size_t>(n));
}

int
listen_at(const char* name, bool system)
{
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	sockaddr_un addr;
	socklen_t len = abstract_address(&addr, name, system);
	if (len == 0 || bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0
		|| listen(fd, 16) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

int
connect_at(const char* name, bool system)
{
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	sockaddr_un addr;
	socklen_t len = abstract_address(&addr, name, system);
	if (len == 0 || connect(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

// The signed-in account. Missing or unreadable means only root may pass.
int
session_uid(uid_t* uid)
{
	int fd = open("/run/kanso/active-uid", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	char buf[32];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	char* end = nullptr;
	unsigned long value = strtoul(buf, &end, 10);
	if (end == buf || value > 0xfffffffful)
		return -1;
	*uid = static_cast<uid_t>(value);
	return 0;
}

}  // namespace

int
service_listen(const char* name)
{
	return listen_at(name, false);
}

int
service_connect(const char* name)
{
	return connect_at(name, false);
}

int
service_listen_system(const char* name)
{
	return listen_at(name, true);
}

int
service_connect_system(const char* name)
{
	return connect_at(name, true);
}

int
service_peer_session(int fd, int* pidfd)
{
	if (pidfd != nullptr)
		*pidfd = -1;
	if (fd < 0)
		return -1;
	struct ucred cred;
	socklen_t len = sizeof(cred);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
		return -1;
	int peer = -1;
	len = sizeof(peer);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERPIDFD, &peer, &len) != 0 || peer < 0)
		return -1;
	// The pidfd still names the process that connected.
	if (syscall(SYS_pidfd_send_signal, peer, 0, nullptr, 0) != 0) {
		close(peer);
		return -1;
	}
	if (cred.uid != 0) {
		uid_t session = 0;
		if (session_uid(&session) != 0 || cred.uid != session) {
			close(peer);
			return -1;
		}
	}
	if (pidfd != nullptr)
		*pidfd = peer;
	else
		close(peer);
	return 0;
}

int
service_send_fds(int fd, const void* header, size_t headerSize, const int* fds,
	size_t fdCount)
{
	if (fd < 0 || (header == nullptr && headerSize > 0) || fdCount > 8)
		return -1;
	iovec iov;
	iov.iov_base = const_cast<void*>(header);
	iov.iov_len = headerSize;
	char control[CMSG_SPACE(sizeof(int) * 8)];
	msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	if (fdCount > 0 && fds != nullptr) {
		msg.msg_control = control;
		msg.msg_controllen = CMSG_SPACE(sizeof(int) * fdCount);
		cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int) * fdCount);
		memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * fdCount);
	}
	ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
	return n < 0 ? -1 : 0;
}

int
service_recv_fds(int fd, void* header, size_t headerSize, int* fds,
	size_t fdCapacity)
{
	if (fd < 0 || fdCapacity > 8)
		return -1;
	iovec iov;
	iov.iov_base = header;
	iov.iov_len = headerSize;
	char control[CMSG_SPACE(sizeof(int) * 8)];
	msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t n = recvmsg(fd, &msg, 0);
	if (n < 0)
		return -1;
	int got = 0;
	for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
		cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
			continue;
		size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
		size_t count = bytes / sizeof(int);
		const int* incoming = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
		for (size_t i = 0; i < count; i++) {
			if (fds != nullptr && static_cast<size_t>(got) < fdCapacity)
				fds[got] = incoming[i];
			else
				close(incoming[i]);
			got++;
		}
	}
	return got;
}

}  // namespace media
}  // namespace kanso
