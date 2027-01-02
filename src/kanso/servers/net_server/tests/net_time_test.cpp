// The clock from the network, against a made-up time server on this PC.
// Never moves the clock.
#include "NetworkTime.h"

#include <arpa/inet.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <thread>
#include <time.h>
#include <unistd.h>

static int sBad;
static std::atomic<int> sMode(0);
static std::atomic<bool> sStop(false);

static void
Check(bool good, const char* what)
{
	printf("%s: %s\n", good ? "PASS" : "FAIL", what);
	sBad += good ? 0 : 1;
}

static void
Put(unsigned char* at, int64_t ns)
{
	uint32_t seconds = htonl((uint32_t)(ns / 1000000000 + 2208988800LL));
	uint32_t part = htonl((uint32_t)(((uint64_t)(ns % 1000000000) << 32)
		/ 1000000000));
	memcpy(at, &seconds, 4);
	memcpy(at + 4, &part, 4);
}

// 0: an hour ahead. 1: not in sync. 2: somebody else's answer. 3: silent.
// 4: a wrong answer first, then the right one.
static void
Serve(int fd)
{
	while (!sStop) {
		unsigned char p[48];
		struct sockaddr_in from;
		socklen_t length = sizeof(from);
		if (recvfrom(fd, p, 48, 0, (struct sockaddr*)&from, &length) != 48)
			continue;
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		int64_t ns = (now.tv_sec + 3600) * 1000000000LL + now.tv_nsec;
		int mode = sMode;
		if (mode == 3)
			continue;
		memcpy(p + 24, p + 40, 8);
		p[0] = mode == 1 ? 0xe4 : 0x24;
		p[1] = 2;
		Put(p + 32, ns);
		Put(p + 40, ns);
		if (mode == 2 || mode == 4) {
			p[24] ^= 1;
			sendto(fd, p, 48, 0, (struct sockaddr*)&from, length);
			p[24] ^= 1;
		}
		if (mode != 2)
			sendto(fd, p, 48, 0, (struct sockaddr*)&from, length);
	}
}

int
main()
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in at = {};
	at.sin_family = AF_INET;
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bind(fd, (struct sockaddr*)&at, sizeof(at));
	socklen_t length = sizeof(at);
	getsockname(fd, (struct sockaddr*)&at, &length);
	struct timeval wait = {0, 200000};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
	std::string port = std::to_string(ntohs(at.sin_port));
	std::thread server(Serve, fd);

	int64_t offset = 0;
	Check(kanso::AskTime("127.0.0.1", port.c_str(), &offset).empty()
		&& llabs(offset - 3600000000000LL) < 20000000, "an hour off is found");
	sMode = 1;
	Check(!kanso::AskTime("127.0.0.1", port.c_str(), &offset).empty(),
		"a server that is not in sync is not believed");
	sMode = 2;
	Check(!kanso::AskTime("127.0.0.1", port.c_str(), &offset).empty(),
		"nor an answer to another question");
	sMode = 4;
	Check(kanso::AskTime("127.0.0.1", port.c_str(), &offset).empty(),
		"the right answer after it still counts");
	sMode = 3;
	Check(!kanso::AskTime("127.0.0.1", port.c_str(), &offset).empty(),
		"a silent server is given up");
	Check(!kanso::AskTime("no-such-host.invalid", port.c_str(), &offset)
		.empty(), "a name that is not there too");
	Check(!kanso::MoveClock(-60LL * 365 * 86400 * 1000000000).empty(),
		"1966 is refused");

	kanso::TimeChoice choice;
	choice.sync = false;
	choice.servers = {"time.example", "10.0.0.1"};
	kanso::TimeChoice read;
	Check(kanso::ReadTimeNode(kanso::TimeNode(choice), &read) && !read.sync
		&& read.servers == choice.servers, "the choice reads back the same");
	Check(!kanso::ReadTimeNode("clock 2\n", &read)
		&& !kanso::ReadTimeNode("clock 1\nleap=1\n", &read)
		&& !kanso::ReadTimeNode("clock 1\nserver=a b\n", &read),
		"what is not known is left alone");
	Check(kanso::ReadTimeNode("clock 1\n", &read) && read.sync,
		"on, when nothing was chosen");

	sStop = true;
	server.join();
	close(fd);
	printf("%s\n", sBad == 0 ? "ALL PASS" : "FAILED");
	return sBad != 0;
}
