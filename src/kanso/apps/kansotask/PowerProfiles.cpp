/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "PowerProfiles.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

const char kSocketName[] = "kanso/power";
const int kTimeoutSeconds = 2;

bool Exchange(const std::string& request, std::string& reply)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;

	timeval timeout = {kTimeoutSeconds, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

	// An abstract socket: the name starts after a zero byte.
	sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, kSocketName, sizeof(kSocketName) - 1);
	socklen_t size = offsetof(sockaddr_un, sun_path) + sizeof(kSocketName);

	std::string line = request + "\n";
	bool ok = connect(fd, reinterpret_cast<sockaddr*>(&address), size) == 0
		&& send(fd, line.data(), line.size(), MSG_NOSIGNAL)
			== static_cast<ssize_t>(line.size());
	char buffer[512];
	ssize_t length;
	while (ok && (length = recv(fd, buffer, sizeof(buffer), 0)) > 0)
		reply.append(buffer, static_cast<size_t>(length));
	close(fd);
	return ok && !reply.empty();
}

} // namespace

PowerState AskPowerService(const std::string& request)
{
	PowerState state;
	std::string reply;
	if (!Exchange(request, reply)) {
		if (request != "get")
			state.error = "The power service does not answer.";
		return state;
	}
	if (reply.compare(0, 4, "ERR ") == 0) {
		std::string error = reply.substr(4, reply.find('\n') - 4);
		if (request != "get")
			state = AskPowerService("get");
		state.error = error;
		return state;
	}

	std::istringstream lines(reply);
	std::string line;
	while (std::getline(lines, line)) {
		size_t equals = line.find('=');
		if (equals == std::string::npos)
			continue;
		std::string key = line.substr(0, equals);
		std::string value = line.substr(equals + 1);
		if (key == "profile")
			state.profile = value;
		else if (key == "idle")
			state.idle = value;
		else if (key == "governor")
			state.governor = value;
		else if (key == "min_khz")
			state.minMHz = std::strtod(value.c_str(), nullptr) / 1000.0;
		else if (key == "max_khz")
			state.maxMHz = std::strtod(value.c_str(), nullptr) / 1000.0;
	}
	state.available = !state.profile.empty() || !state.idle.empty();
	return state;
}
