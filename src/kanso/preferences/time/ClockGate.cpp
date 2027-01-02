/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "ClockGate.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>


static const char kGateName[] = "kanso/init/accounts";


// Sends one request to the account helper and reads its answer.
static status_t
call_gate(const char* request)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_ERROR;

	sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, kGateName, sizeof(kGateName) - 1);
	socklen_t length = (socklen_t)(offsetof(sockaddr_un, sun_path)
		+ sizeof(kGateName));
	if (connect(fd, (sockaddr*)&address, length) != 0) {
		close(fd);
		return B_ERROR;
	}
	timeval wait = {10, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));

	const char* data = request;
	size_t left = strlen(request);
	while (left > 0) {
		ssize_t wrote = send(fd, data, left, MSG_NOSIGNAL);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return B_ERROR;
		}
		data += wrote;
		left -= (size_t)wrote;
	}
	// The helper reads to end of input before it answers.
	shutdown(fd, SHUT_WR);

	char reply[16];
	size_t got = 0;
	while (got < sizeof(reply) - 1) {
		ssize_t n = recv(fd, reply + got, sizeof(reply) - 1 - got, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		got += (size_t)n;
	}
	close(fd);
	reply[got] = '\0';

	if (strncmp(reply, "ok\n", 3) == 0)
		return B_OK;
	return B_PERMISSION_DENIED;
}


status_t
set_clock_through_gate(time_t seconds)
{
	char request[48];
	snprintf(request, sizeof(request), "clock\n%lld\n", (long long)seconds);
	return call_gate(request);
}


status_t
set_zone_through_gate(const char* zoneID)
{
	if (zoneID == NULL || strlen(zoneID) == 0 || strlen(zoneID) > 64)
		return B_BAD_VALUE;
	char request[80];
	snprintf(request, sizeof(request), "zone\n%s\n", zoneID);
	return call_gate(request);
}


status_t
set_login_keymap_through_gate(const char* name)
{
	if (name == NULL || strlen(name) == 0 || strlen(name) > 64
		|| strpbrk(name, "\r\n/") != NULL)
		return B_BAD_VALUE;
	char request[80];
	snprintf(request, sizeof(request), "keymap\n%s\n", name);
	return call_gate(request);
}
