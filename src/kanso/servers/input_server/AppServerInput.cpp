#include "AppServerInput.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <poll.h>
#include <sys/socket.h>


AppServerInput::AppServerInput(void (*onScreen)(int width, int height,
		void* user), void* user)
	:
	fOnScreen(onScreen),
	fUser(user),
	fFd(-1)
{
	pthread_mutex_init(&fLock, NULL);
}


AppServerInput::~AppServerInput()
{
	Close();
	pthread_mutex_destroy(&fLock);
}


status_t
AppServerInput::Connect()
{
	pthread_mutex_lock(&fLock);
	status_t status = _Connect();
	pthread_mutex_unlock(&fLock);
	return status;
}


void
AppServerInput::Close()
{
	pthread_mutex_lock(&fLock);
	_Close();
	pthread_mutex_unlock(&fLock);
}


status_t
AppServerInput::Send(const kanso_input_event* events, int count)
{
	pthread_mutex_lock(&fLock);
	status_t status = _Send(events, count);
	pthread_mutex_unlock(&fLock);
	return status;
}


void
AppServerInput::UpdateScreen()
{
	// Send() looks for a new size itself, so there is no need to wait for it.
	if (pthread_mutex_trylock(&fLock) != 0)
		return;
	DrainScreen();
	pthread_mutex_unlock(&fLock);
}


status_t
AppServerInput::_Connect()
{
	if (fFd >= 0)
		return B_OK;

	struct sockaddr_un address;
	socklen_t length = kanso_input_socket_address(&address, getuid());
	if (length == 0)
		return B_BAD_VALUE;

	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	if (connect(fd, (struct sockaddr*)&address, length) < 0) {
		int err = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(err);
	}
	fFd = fd;
	return B_OK;
}


void
AppServerInput::_Close()
{
	if (fFd >= 0) {
		close(fFd);
		fFd = -1;
	}
}


status_t
AppServerInput::DrainScreen()
{
	if (fFd < 0)
		return B_NO_INIT;

	for (;;) {
		kanso_input_screen screen;
		ssize_t n = recv(fFd, &screen, sizeof(screen), MSG_DONTWAIT);
		if (n < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return B_OK;
			int err = errno;
			_Close();
			return B_FROM_POSIX_ERROR(err);
		}
		if (n == 0) {
			_Close();
			return B_ERROR;
		}
		if (n == (ssize_t)sizeof(screen)
			&& screen.magic == KANSO_INPUT_SCREEN_MAGIC
			&& screen.version == KANSO_INPUT_VERSION
			&& screen.type == KANSO_INPUT_SCREEN_BOUNDS
			&& fOnScreen != NULL) {
			fOnScreen(screen.width, screen.height, fUser);
		}
	}
}


status_t
AppServerInput::_Send(const kanso_input_event* events, int count)
{
	if (count < 0)
		return B_BAD_VALUE;
	if (count == 0)
		return B_OK;

	status_t status = _Connect();
	if (status != B_OK)
		return status;
	status = DrainScreen();
	if (status != B_OK)
		return status;

#pragma pack(push, 1)
	struct packet {
		kanso_input_batch_header header;
		kanso_input_event events[KANSO_INPUT_MAX_BATCH];
	};
#pragma pack(pop)

	int offset = 0;
	while (offset < count) {
		int batch = count - offset;
		if (batch > KANSO_INPUT_MAX_BATCH)
			batch = KANSO_INPUT_MAX_BATCH;

		packet body;
		memset(&body, 0, sizeof(body.header));
		body.header.magic = KANSO_INPUT_BATCH_MAGIC;
		body.header.version = KANSO_INPUT_VERSION;
		body.header.count = (uint16_t)batch;
		memcpy(body.events, events + offset,
			(size_t)batch * sizeof(kanso_input_event));

		size_t bytes = sizeof(body.header)
			+ (size_t)batch * sizeof(kanso_input_event);
		// app_server is the only reader. A blocking send here freezes the
		// pointer for as long as that reader is stuck. Wait briefly, then
		// keep the connection and let the next batch try again.
		ssize_t wrote = send(fFd, &body, bytes, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (wrote < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			pollfd wait;
			wait.fd = fFd;
			wait.events = POLLOUT;
			wait.revents = 0;
			int ready = poll(&wait, 1, 20);
			if (ready > 0) {
				wrote = send(fFd, &body, bytes,
					MSG_NOSIGNAL | MSG_DONTWAIT);
			} else {
				return B_TIMED_OUT;
			}
		}
		if (wrote != (ssize_t)bytes) {
			if (wrote < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
				return B_TIMED_OUT;
			int err = errno;
			_Close();
			if (wrote < 0)
				return B_FROM_POSIX_ERROR(err);
			return B_ERROR;
		}
		offset += batch;
	}
	return B_OK;
}
