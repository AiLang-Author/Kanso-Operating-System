#include "PrinterState.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

const ReadyPrinter*
PrinterState::Find(const std::string& queue) const
{
	for (const ReadyPrinter& printer : printers) {
		if (printer.queue == queue)
			return &printer;
	}
	return NULL;
}


PrinterState
PrinterState::Parse(const std::string& text)
{
	PrinterState state;
	int job = 0;
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(start, end - start);
		start = end + 1;
		size_t equals = line.find('=');
		if (equals == std::string::npos)
			continue;
		std::string key = line.substr(0, equals);
		std::string value = line.substr(equals + 1);
		bool yes = value == "1";
		if (key == "ready")
			state.ready = yes;
		else if (key == "printer") {
			state.printers.push_back(ReadyPrinter());
			state.printers.back().queue = value;
		} else if (key == "nodriver")
			state.noDriver.push_back(value);
		else if (key == "job")
			job = atoi(value.c_str());
		else if (key == "jobstate" && job > 0)
			state.jobs[job] = value;
		else if (!state.printers.empty()) {
			ReadyPrinter& printer = state.printers.back();
			if (key == "name")
				printer.name = value;
			else if (key == "model")
				printer.model = value;
			else if (key == "place")
				printer.place = value;
			else if (key == "media")
				printer.media = value;
			else if (key == "state")
				printer.state = value;
			else if (key == "reason")
				printer.reason = value;
			else if (key == "trouble")
				printer.trouble = yes;
			else if (key == "color")
				printer.color = yes;
			else if (key == "duplex")
				printer.duplex = yes;
			else if (key == "seen")
				printer.seen = yes;
		}
	}
	return state;
}


PrinterState
PrinterState::Read()
{
	std::string text;
	int fd = open("/var/run/kanso-printers/state", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		char buffer[4096];
		ssize_t size;
		while ((size = read(fd, buffer, sizeof(buffer))) > 0
			&& text.size() < 1024 * 1024)
			text.append(buffer, size);
		close(fd);
	}
	return Parse(text);
}


bool
PrinterState::Ask(const char* what)
{
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	strcpy(address.sun_path, "/var/run/kanso-printers/ask");
	bool sent = sendto(fd, what, strlen(what), MSG_DONTWAIT,
		(struct sockaddr*)&address, sizeof(address)) >= 0;
	close(fd);
	return sent;
}
