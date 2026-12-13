// Clean-process peer for the libkanso cross-process port tests.
// The parent forks and execs this binary so the child does not inherit
// the parent's ports, mutexes, or cached sockets.
#include "port/Port.h"

#include <OS.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr bigtime_t kTimeout = 3000000;

int
Peer(int argc, char** argv)
{
	if (argc != 4) {
		std::fprintf(stderr, "usage: peer <team> <port>\n");
		return 2;
	}
	team_id parentTeam = static_cast<team_id>(std::strtol(argv[2], nullptr, 10));
	port_id parentPort = static_cast<port_id>(std::strtol(argv[3], nullptr, 10));
	port_id mine = create_port(8, "l6-xpeer");
	if (mine < 0) {
		std::fprintf(stderr, "create_port %d\n", static_cast<int>(mine));
		return 1;
	}

	std::atomic<bool> stop{false};
	std::atomic<bool> ack1{false};
	std::atomic<bool> bigOk{false};
	std::thread reader([&] {
		while (!stop.load()) {
			ssize_t size = port_buffer_size_etc(mine, B_RELATIVE_TIMEOUT, 200000);
			if (size == B_TIMED_OUT || size == B_WOULD_BLOCK || size == B_INTERRUPTED)
				continue;
			if (size < 0)
				break;
			std::vector<char> buf(static_cast<size_t>(size > 0 ? size : 1));
			int32 code = 0;
			ssize_t got = read_port(mine, &code, buf.data(), static_cast<size_t>(size));
			if (got < 0)
				break;
			if (code == 'ACK1') {
				ack1.store(true);
				continue;
			}
			if (code == 'BIG!') {
				bool ok = got > 40 * 1024 && buf[0] == 'A'
					&& buf[static_cast<size_t>(got) - 1] == 'Z';
				bigOk.store(ok);
				const char reply[] = "ackb";
				kanso::ipc::SendToPort(parentTeam, parentPort, 'ACKB', reply, 4,
					B_RELATIVE_TIMEOUT, kTimeout, nullptr, 0);
			}
		}
	});

	std::printf("ready %d %d\n", static_cast<int>(::getpid()), static_cast<int>(mine));
	std::fflush(stdout);

	const char ping[] = "ping";
	status_t status = kanso::ipc::SendToPort(parentTeam, parentPort, 'PING', ping, 4,
		B_RELATIVE_TIMEOUT, kTimeout, nullptr, 0);
	for (int i = 0; i < 50 && !ack1.load(); i++)
		::usleep(100000);
	bool gotAck = ack1.load();
	std::printf("child_ping %d %d\n", static_cast<int>(status), gotAck ? 1 : 0);
	std::fflush(stdout);

	for (int i = 0; i < 50 && !bigOk.load(); i++)
		::usleep(100000);
	bool big = bigOk.load();
	std::printf("child_big %d\n", big ? 1 : 0);
	std::fflush(stdout);

	stop.store(true);
	write_port(mine, 0, nullptr, 0);
	reader.join();
	delete_port(mine);
	return status == B_OK && gotAck && big ? 0 : 1;
}

int
Find(int argc, char** argv)
{
	if (argc != 3) {
		std::fprintf(stderr, "usage: find <name>\n");
		return 2;
	}
	port_id id = find_port(argv[2]);
	port_info info;
	status_t status = _get_port_info(id, &info, sizeof(info));
	std::printf("found %d %d %d\n", static_cast<int>(id), static_cast<int>(status),
		status == B_OK ? static_cast<int>(info.team) : -1);
	std::fflush(stdout);
	return id >= 0 && status == B_OK ? 0 : 1;
}

int
Uid(int argc, char** argv)
{
	if (argc != 4) {
		std::fprintf(stderr, "usage: uid <team> <port>\n");
		return 2;
	}
	if (::seteuid(65534) != 0) {
		std::printf("uid_send skip\n");
		std::fflush(stdout);
		return 0;
	}
	team_id team = static_cast<team_id>(std::strtol(argv[2], nullptr, 10));
	port_id port = static_cast<port_id>(std::strtol(argv[3], nullptr, 10));
	const char byte = 'x';
	status_t first = kanso::ipc::SendToPort(team, port, 1, &byte, 1, 0, 0,
		nullptr, 0);
	status_t second = kanso::ipc::SendToPort(team, port, 1, &byte, 1, 0, 0,
		nullptr, 0);
	std::printf("uid_send %d %d\n", static_cast<int>(first), static_cast<int>(second));
	std::fflush(stdout);
	return 0;
}

constexpr int kFloodCount = 2000;

// Sends kFloodCount numbered messages to a small port faster than its owner
// reads them. Every send must succeed: a full queue blocks the sender.
int
Flood(int argc, char** argv)
{
	if (argc != 4) {
		std::fprintf(stderr, "usage: flood <team> <port>\n");
		return 2;
	}
	team_id team = static_cast<team_id>(std::strtol(argv[2], nullptr, 10));
	port_id port = static_cast<port_id>(std::strtol(argv[3], nullptr, 10));
	int count = kFloodCount;
	std::vector<char> payload(1500, 'p');
	for (int i = 0; i < count; i++) {
		status_t status = kanso::ipc::SendToPort(team, port, i, payload.data(),
			payload.size(), B_RELATIVE_TIMEOUT, 10000000, nullptr, 0);
		if (status != B_OK) {
			std::printf("flood_failed %d %d\n", i, static_cast<int>(status));
			std::fflush(stdout);
			return 1;
		}
	}
	std::printf("flood_sent %d\n", count);
	std::fflush(stdout);
	return 0;
}

}  // namespace

int
main(int argc, char** argv)
{
	if (argc < 2)
		return 2;
	if (std::strcmp(argv[1], "peer") == 0)
		return Peer(argc, argv);
	if (std::strcmp(argv[1], "find") == 0)
		return Find(argc, argv);
	if (std::strcmp(argv[1], "uid") == 0)
		return Uid(argc, argv);
	if (std::strcmp(argv[1], "flood") == 0)
		return Flood(argc, argv);
	std::fprintf(stderr, "unknown mode %s\n", argv[1]);
	return 2;
}
