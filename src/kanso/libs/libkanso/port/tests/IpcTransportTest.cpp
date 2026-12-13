#include "port/Port.h"
#include "core/tests/TestPaths.h"
#include "core/tests/TestTime.h"

#include <OS.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002U
#endif
#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#define F_SEAL_SHRINK 0x0002
#define F_SEAL_GROW 0x0004
#define F_SEAL_WRITE 0x0008
#endif

namespace {

constexpr bigtime_t kTimeout = 3000000;

class LineReader {
public:
	explicit LineReader(int fd)
		: fFd(fd)
	{
	}

	bool Next(std::string* line, int timeoutMs)
	{
		auto deadline = std::chrono::steady_clock::now()
			+ std::chrono::milliseconds(timeoutMs);
		for (;;) {
			auto pos = fPending.find('\n');
			if (pos != std::string::npos) {
				*line = fPending.substr(0, pos);
				fPending.erase(0, pos + 1);
				return true;
			}
			int left = static_cast<int>(std::chrono::duration_cast<
				std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
				.count());
			if (left < 0)
				return false;
			pollfd pfd;
			pfd.fd = fFd;
			pfd.events = POLLIN;
			pfd.revents = 0;
			int pr = ::poll(&pfd, 1, left);
			if (pr <= 0)
				return false;
			char buf[256];
			ssize_t n = ::read(fFd, buf, sizeof(buf));
			if (n <= 0)
				return false;
			fPending.append(buf, buf + n);
		}
	}

private:
	int fFd;
	std::string fPending;
};

struct Child {
	pid_t pid = -1;
	int stdoutFd = -1;

	~Child()
	{
		if (stdoutFd >= 0)
			::close(stdoutFd);
		if (pid > 0) {
			int status = 0;
			::waitpid(pid, &status, 0);
		}
	}
};

bool
Spawn(const char* mode, const char* arg2, const char* arg3, Child* child)
{
	// Built before fork(): the child must not allocate before execl.
	static const std::string helper = TestPath(L6_TRANSPORT_HELPER);
	int pipes[2];
	if (::pipe(pipes) != 0)
		return false;
	pid_t pid = ::fork();
	if (pid < 0) {
		::close(pipes[0]);
		::close(pipes[1]);
		return false;
	}
	if (pid == 0) {
		::dup2(pipes[1], STDOUT_FILENO);
		::close(pipes[0]);
		::close(pipes[1]);
		if (arg3 != nullptr)
			::execl(helper.c_str(), helper.c_str(), mode, arg2, arg3, nullptr);
		else
			::execl(helper.c_str(), helper.c_str(), mode, arg2, nullptr);
		_exit(127);
	}
	::close(pipes[1]);
	child->pid = pid;
	child->stdoutFd = pipes[0];
	return true;
}

int
MakeSealed(const std::vector<char>& bytes)
{
	int fd = static_cast<int>(::syscall(SYS_memfd_create, "l6-msg",
		MFD_CLOEXEC | MFD_ALLOW_SEALING));
	if (fd < 0)
		return -1;
	if (::ftruncate(fd, static_cast<off_t>(bytes.size())) != 0) {
		::close(fd);
		return -1;
	}
	void* mapped = ::mmap(nullptr, bytes.size(), PROT_READ | PROT_WRITE, MAP_SHARED,
		fd, 0);
	if (mapped == MAP_FAILED) {
		::close(fd);
		return -1;
	}
	std::memcpy(mapped, bytes.data(), bytes.size());
	::munmap(mapped, bytes.size());
	if (::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) != 0) {
		::close(fd);
		return -1;
	}
	return fd;
}

}  // namespace

TEST(L6_IpcTransport, RoundTripAndMemfd)
{
	port_id mine = create_port(8, "l6-xparent");
	ASSERT_GT(mine, 0);

	std::atomic<bool> stop{false};
	std::atomic<int> pings{0};
	std::atomic<bool> ackB{false};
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
			if (code == 'PING')
				pings.fetch_add(1);
			if (code == 'ACKB')
				ackB.store(true);
		}
	});

	std::string team = std::to_string(static_cast<int>(::getpid()));
	std::string port = std::to_string(static_cast<int>(mine));
	Child child;
	ASSERT_TRUE(Spawn("peer", team.c_str(), port.c_str(), &child));
	LineReader lines(child.stdoutFd);

	std::string ready;
	ASSERT_TRUE(lines.Next(&ready, ScaledMillis(5000))) << ready;
	int childPid = 0;
	int childPort = 0;
	ASSERT_EQ(std::sscanf(ready.c_str(), "ready %d %d", &childPid, &childPort), 2);
	ASSERT_GT(childPort, 0);

	for (int i = 0; i < 50 && pings.load() == 0; i++)
		::usleep(100000);
	ASSERT_GE(pings.load(), 1);

	const char ack[] = "ack1";
	status_t status = kanso::ipc::SendToPort(childPid, childPort, 'ACK1', ack, 4,
		B_RELATIVE_TIMEOUT, kTimeout, nullptr, 0);
	EXPECT_EQ(status, B_OK);

	// Over the 256 KB inline port limit: a memfd payload has its own cap.
	std::vector<char> blob(8 * 1024 * 1024);
	blob.front() = 'A';
	blob.back() = 'Z';
	for (size_t i = 1; i + 1 < blob.size(); i++)
		blob[i] = static_cast<char>('a' + (i % 26));
	int memfd = MakeSealed(blob);
	ASSERT_GE(memfd, 0);
	status = kanso::ipc::SendToPort(childPid, childPort, 'BIG!', nullptr, 0,
		B_RELATIVE_TIMEOUT | kanso::ipc::kSendMemfdPayload, kTimeout, &memfd, 1);
	::close(memfd);
	EXPECT_EQ(status, B_OK);

	std::string pingLine;
	std::string bigLine;
	ASSERT_TRUE(lines.Next(&pingLine, 5000)) << pingLine;
	ASSERT_TRUE(lines.Next(&bigLine, 5000)) << bigLine;
	int pingStatus = 0;
	int pingAck = 0;
	int bigFlag = 0;
	EXPECT_EQ(std::sscanf(pingLine.c_str(), "child_ping %d %d", &pingStatus, &pingAck), 2);
	EXPECT_EQ(pingStatus, static_cast<int>(B_OK));
	EXPECT_EQ(pingAck, 1);
	EXPECT_EQ(std::sscanf(bigLine.c_str(), "child_big %d", &bigFlag), 1);
	EXPECT_EQ(bigFlag, 1);

	for (int i = 0; i < 50 && !ackB.load(); i++)
		::usleep(100000);
	EXPECT_TRUE(ackB.load());

	stop.store(true);
	write_port(mine, 0, nullptr, 0);
	reader.join();
	delete_port(mine);

	int waitStatus = 0;
	ASSERT_EQ(::waitpid(child.pid, &waitStatus, 0), child.pid);
	child.pid = -1;
	EXPECT_TRUE(WIFEXITED(waitStatus));
	EXPECT_EQ(WEXITSTATUS(waitStatus), 0);
}

TEST(L6_IpcTransport, FindPortPublishedName)
{
	port_id port = create_port(1, "l6-xsvc");
	ASSERT_GT(port, 0);
	std::string name = "l6-xsvc-" + std::to_string(static_cast<int>(::getpid()));
	ASSERT_EQ(kanso_publish_port(port, name.c_str()), B_OK);

	Child child;
	ASSERT_TRUE(Spawn("find", name.c_str(), nullptr, &child));
	LineReader lines(child.stdoutFd);
	std::string found;
	ASSERT_TRUE(lines.Next(&found, ScaledMillis(5000))) << found;
	int id = 0;
	int status = 0;
	int team = 0;
	ASSERT_EQ(std::sscanf(found.c_str(), "found %d %d %d", &id, &status, &team), 3);
	EXPECT_EQ(id, static_cast<int>(port));
	EXPECT_EQ(status, static_cast<int>(B_OK));
	EXPECT_EQ(team, static_cast<int>(::getpid()));

	int waitStatus = 0;
	ASSERT_EQ(::waitpid(child.pid, &waitStatus, 0), child.pid);
	child.pid = -1;
	EXPECT_TRUE(WIFEXITED(waitStatus));
	EXPECT_EQ(WEXITSTATUS(waitStatus), 0);
	delete_port(port);
}

// A sender that outruns a small port blocks until the owner reads; no
// message is dropped and the order holds. A dropped message once left
// app_server waiting forever for the end of a window update.
TEST(L6_IpcTransport, FullQueueBlocksSender)
{
	port_id port = create_port(4, "l6-flood");
	ASSERT_GT(port, 0);
	std::string team = std::to_string(static_cast<int>(::getpid()));
	std::string id = std::to_string(static_cast<int>(port));

	Child child;
	ASSERT_TRUE(Spawn("flood", team.c_str(), id.c_str(), &child));
	const int kCount = 2000;
	std::vector<char> buf(2048);
	for (int i = 0; i < kCount; i++) {
		int32 code = -1;
		ssize_t got = read_port_etc(port, &code, buf.data(), buf.size(),
			B_RELATIVE_TIMEOUT, bigtime_t(ScaledMillis(10000)) * 1000);
		ASSERT_EQ(got, 1500) << "message " << i;
		ASSERT_EQ(code, i) << "a message was lost or reordered";
		if (i % 100 == 0)
			::usleep(2000);
	}
	LineReader lines(child.stdoutFd);
	std::string sent;
	ASSERT_TRUE(lines.Next(&sent, ScaledMillis(5000))) << sent;
	EXPECT_EQ(sent, "flood_sent 2000");

	int waitStatus = 0;
	ASSERT_EQ(::waitpid(child.pid, &waitStatus, 0), child.pid);
	child.pid = -1;
	EXPECT_TRUE(WIFEXITED(waitStatus));
	EXPECT_EQ(WEXITSTATUS(waitStatus), 0);
	delete_port(port);
}

TEST(L6_IpcTransport, OtherUidRejected)
{
	port_id port = create_port(1, "l6-xuid");
	ASSERT_GT(port, 0);
	std::string team = std::to_string(static_cast<int>(::getpid()));
	std::string id = std::to_string(static_cast<int>(port));
	Child child;
	ASSERT_TRUE(Spawn("uid", team.c_str(), id.c_str(), &child));
	LineReader lines(child.stdoutFd);
	std::string line;
	ASSERT_TRUE(lines.Next(&line, ScaledMillis(5000))) << line;

	int waitStatus = 0;
	ASSERT_EQ(::waitpid(child.pid, &waitStatus, 0), child.pid);
	child.pid = -1;

	if (line == "uid_send skip") {
		delete_port(port);
		GTEST_SKIP() << "seteuid(65534) failed; not root-capable, other-uid rejection not tested";
	}

	// A rejected accept can still let the first sendmsg return B_OK. The
	// message must not land in the queue.
	EXPECT_EQ(port_count(port), 0);
	delete_port(port);
}
