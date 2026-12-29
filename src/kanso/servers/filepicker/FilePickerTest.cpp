// Asks for the file window the way a jailed app does, and reads each copy.
// Run it inside a jail. Outside one the service must refuse it.
// usage: kanso-filepicker-test one|many|hangup

#include "ServiceFd.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>

static std::string
next(int fd)
{
	char text[4096];
	ssize_t size = recv(fd, text, sizeof(text), 0);
	return std::string(text, size > 0 ? static_cast<size_t>(size) : 0);
}

int
main(int argc, char** argv)
{
	const char* mode = argc > 1 ? argv[1] : "one";
	int fd = kanso::media::service_connect_system("file_picker");
	if (fd < 0) {
		perror("connect");
		return 1;
	}
	std::string ask = strcmp(mode, "many") == 0 ? "OPEN many" : "OPEN one";
	send(fd, ask.data(), ask.size(), MSG_NOSIGNAL);
	if (strcmp(mode, "hangup") == 0) {
		sleep(4);
		return 0;
	}
	std::string answer = next(fd);
	printf("%s\n", answer.c_str());
	if (answer.compare(0, 3, "OK ") != 0)
		return answer == "CANCEL" ? 0 : 1;
	int bad = 0;
	for (int n = atoi(answer.c_str() + 3); n > 0; n--) {
		std::string file = next(fd);
		if (file.compare(0, 5, "FILE ") != 0)
			return 1;
		int in = open(file.c_str() + 5, O_RDONLY | O_CLOEXEC);
		char block[65536];
		long long total = 0;
		ssize_t size;
		while (in >= 0 && (size = read(in, block, sizeof(block))) > 0)
			total += size;
		printf("%s %lld bytes\n", file.c_str(), in < 0 ? -1LL : total);
		if (in < 0)
			bad = 1;
		else
			close(in);
	}
	return bad;
}
