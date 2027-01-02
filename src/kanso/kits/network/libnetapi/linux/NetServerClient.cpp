#include "linux/NetServerClient.h"

#include "linux/ServiceAddress.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <vector>

#include <poll.h>
#include <sys/socket.h>

#include <Message.h>
#include <Messenger.h>
#include <NetServer.h>
#include <Roster.h>


namespace kanso {

static status_t
SendOverService(BMessage& message, BMessage* reply, uid_t owner,
	int timeoutSeconds)
{
	sockaddr_un address;
	socklen_t length = kanso_net_server_address(&address, owner);
	if (length == 0)
		return B_NAME_TOO_LONG;

	int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	if (connect(fd, reinterpret_cast<sockaddr*>(&address), length) != 0) {
		int error = errno;
		close(fd);
		if (error == ECONNREFUSED || error == ENOENT)
			return B_NAME_NOT_FOUND;
		return B_FROM_POSIX_ERROR(error);
	}

	ssize_t flatSize = message.FlattenedSize();
	if (flatSize <= 0) {
		close(fd);
		return B_BAD_VALUE;
	}
	std::vector<char> flat((size_t)flatSize);
	status_t status = message.Flatten(&flat[0], flatSize);
	if (status != B_OK) {
		close(fd);
		return status;
	}
	ssize_t sent = send(fd, &flat[0], flat.size(), MSG_NOSIGNAL);
	if (sent < 0) {
		int error = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}

	if (reply == NULL) {
		close(fd);
		return B_OK;
	}

	timeval timeout;
	timeout.tv_sec = timeoutSeconds;
	timeout.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	std::vector<char> incoming(256 * 1024);
	ssize_t got = recv(fd, &incoming[0], incoming.size(), 0);
	int error = errno;
	close(fd);
	if (got < 0) {
		if (error == EAGAIN || error == EWOULDBLOCK || error == ETIMEDOUT)
			return B_TIMED_OUT;
		return B_FROM_POSIX_ERROR(error);
	}
	if (got == 0)
		return B_ERROR;
	return reply->Unflatten(&incoming[0], (size_t)got);
}


status_t
SendToNetServer(BMessage& message, BMessage* reply)
{
	return SendToNetServer(message, reply, 5);
}


status_t
SendToNetServer(BMessage& message, BMessage* reply, int timeoutSeconds)
{
	// BMessenger looks the signature up through the registrar. Until that
	// exists, be_roster is null and the constructor would dereference it.
	// The abstract socket is the path that works.
	if (be_roster != NULL) {
		status_t init = B_ERROR;
		BMessenger messenger(kNetServerSignature, -1, &init);
		if (init == B_OK && messenger.IsValid()) {
			if (reply == NULL)
				return messenger.SendMessage(&message);
			return messenger.SendMessage(&message, reply);
		}
	}
	/* A net_server of this user's own comes first: tests and dev setups
	   run one. The system net_server runs as root, one per machine. */
	status_t status = SendOverService(message, reply, getuid(),
		timeoutSeconds);
	if (status == B_NAME_NOT_FOUND && getuid() != 0)
		status = SendOverService(message, reply, 0, timeoutSeconds);
	return status;
}

} // namespace kanso
