#include "DeviceBroker.h"

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace kanso {
namespace {

const char kBrokerName[] = "kanso/init/devices";

int AskBroker(const char* path, int flags) {
	char request[96];
	char mode = (flags & O_ACCMODE) == O_RDONLY ? 'r' : 'w';
	int len = std::snprintf(request, sizeof(request), "OPEN %c %s\n", mode, path);
	// PID 1 reads at most 63 bytes before the newline.
	if (len <= 0 || len > 63)
		return -ENAMETOOLONG;

	int sock = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (sock < 0)
		return -errno;
	struct timeval tv;
	tv.tv_sec = 3;
	tv.tv_usec = 0;
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	struct sockaddr_un addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	std::memcpy(addr.sun_path + 1, kBrokerName, sizeof(kBrokerName) - 1);
	socklen_t addrLen = static_cast<socklen_t>(
		offsetof(struct sockaddr_un, sun_path) + sizeof(kBrokerName));
	if (::connect(sock, reinterpret_cast<struct sockaddr*>(&addr), addrLen) != 0) {
		int rc = -errno;
		::close(sock);
		return rc;
	}
	if (::write(sock, request, static_cast<size_t>(len)) != len) {
		::close(sock);
		return -EIO;
	}

	// Reply: 'K' with the fd attached, or 'E' and the errno byte.
	unsigned char reply[2] = { 0, 0 };
	struct iovec iov;
	iov.iov_base = reply;
	iov.iov_len = sizeof(reply);
	alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))];
	std::memset(control, 0, sizeof(control));
	struct msghdr msg;
	std::memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t got = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
	int recvErr = errno;
	::close(sock);
	if (got <= 0)
		return got == 0 ? -ECONNRESET : -recvErr;

	int fd = -1;
	for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr;
			c = CMSG_NXTHDR(&msg, c)) {
		if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS
			&& c->cmsg_len >= CMSG_LEN(sizeof(int))) {
			std::memcpy(&fd, CMSG_DATA(c), sizeof(int));
		}
	}
	if (reply[0] != 'K') {
		if (fd >= 0)
			::close(fd);
		int err = got >= 2 && reply[1] != 0 ? reply[1] : EACCES;
		return -err;
	}
	if (fd < 0)
		return -EPROTO;
	// The file status flags belong to the open file, so set them here.
	int fl = fcntl(fd, F_GETFL);
	if (fl >= 0) {
		int want = (flags & O_NONBLOCK) != 0 ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK);
		if (want != fl)
			fcntl(fd, F_SETFL, want);
	}
	return fd;
}

}  // namespace

int OpenDevice(const char* path, int flags) {
	if (path == nullptr || path[0] != '/')
		return -EINVAL;
	int access = flags & (O_ACCMODE | O_NONBLOCK);
	if (geteuid() == 0) {
		int fd = ::open(path, access | O_CLOEXEC | O_NOCTTY);
		return fd < 0 ? -errno : fd;
	}
	return AskBroker(path, access);
}

}  // namespace kanso
