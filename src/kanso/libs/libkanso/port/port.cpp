// Process-local Kanso ports. Semantics follow the kernel port.cpp paths
// the public API actually exposes: capacity, close vs delete, timeouts.
// Writers block on a private futex. The epoll fd is only a doorbell for
// later wait_for_objects; it is not the writer wait.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "port/Port.h"
#include "thread/team.h"

#include "core/IdTable.h"
#include "core/Timeout.h"

#include <OS.h>

#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <cstring>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr int32 kMaxPorts = 4096;
constexpr int32 kMaxQueueLength = 4096;
constexpr size_t kMaxMessageSize = 256 * 1024;
// Inline payloads go through the socket buffer and keep the port limit.
// A memfd payload is how a large BMessage travels (IPC_TRANSPORT.md section 3),
// Kanso's pass-by-area, which has no 256 KB limit: an archived screen-sized
// BBitmap is several MB. The receiver maps it, so cap it far higher.
constexpr size_t kMaxMemfdMessageSize = 256 * 1024 * 1024;
constexpr uint32 kWireMemfd = 1;
constexpr uint32 kServiceHelloMagic = 0x506b6e72u;  // 'rnkP'
constexpr int kMaxClients = 128;
constexpr size_t kConnCacheMax = 64;

// Kernel-only read flag (private/kernel/port.h). Honored so a peek does
// not consume the message. Not a public header constant.
constexpr uint32 kPeekPortMessage = 0x100;

struct Message {
	int32 code = 0;
	uid_t sender = 0;
	gid_t senderGroup = 0;
	team_id senderTeam = -1;
	std::vector<uint8_t> bytes;
	int memfd = -1;
	void* map = nullptr;
	size_t mapLen = 0;
	std::vector<int> fds;

	Message() = default;
	Message(const Message&) = delete;
	Message& operator=(const Message&) = delete;
	Message(Message&& other) noexcept
		: code(other.code),
		  sender(other.sender),
		  senderGroup(other.senderGroup),
		  senderTeam(other.senderTeam),
		  bytes(std::move(other.bytes)),
		  memfd(other.memfd),
		  map(other.map),
		  mapLen(other.mapLen),
		  fds(std::move(other.fds))
	{
		other.memfd = -1;
		other.map = nullptr;
		other.mapLen = 0;
	}
	Message& operator=(Message&& other) noexcept
	{
		if (this != &other) {
			this->~Message();
			new (this) Message(std::move(other));
		}
		return *this;
	}
	~Message()
	{
		if (map != nullptr && map != MAP_FAILED)
			::munmap(map, mapLen);
		if (memfd >= 0)
			::close(memfd);
		for (int fd : fds) {
			if (fd >= 0)
				::close(fd);
		}
	}

	size_t Size() const
	{
		return map != nullptr ? mapLen : bytes.size();
	}
};

struct Waiter {
	std::atomic<uint32_t> flag{0};
	Waiter* next = nullptr;
	Waiter* prev = nullptr;
	bool queued = false;
};

struct WaitQueue {
	Waiter* head = nullptr;
	Waiter* tail = nullptr;

	void Enqueue(Waiter* w)
	{
		w->next = nullptr;
		w->prev = tail;
		w->queued = true;
		if (tail != nullptr)
			tail->next = w;
		else
			head = w;
		tail = w;
	}

	void Remove(Waiter* w)
	{
		if (!w->queued)
			return;
		if (w->prev != nullptr)
			w->prev->next = w->next;
		else
			head = w->next;
		if (w->next != nullptr)
			w->next->prev = w->prev;
		else
			tail = w->prev;
		w->next = nullptr;
		w->prev = nullptr;
		w->queued = false;
	}
};

struct Port {
	std::mutex mu;
	WaitQueue readers;
	WaitQueue writers;
	std::deque<Message> messages;
	port_id id = -1;
	team_id owner = -1;
	// Discovery proxy: get_port_info reports this team (the server pid).
	// -1 means "report owner".
	team_id reportedTeam = -1;
	char name[B_OS_NAME_LENGTH] = {};
	int32 capacity = 0;
	// Free write slots. Waiters decrement it (may go negative) so a slot
	// freed by a reader is handed to the oldest waiter, not a barging writer.
	int32 writeCount = 0;
	int32 totalCount = 0;
	bool closed = false;
	bool deleted = false;
	bool readable = false;
	bool proxy = false;
	// The listener stopped reading client sockets because the queue is full.
	// A reader that frees a slot wakes it through wakeFd.
	bool listenerParked = false;
	int eventFd = -1;
	int epollFd = -1;
	int wakeFd = -1;
	int listenFd = -1;
	// A port can be published under two names (registrar and system:roster).
	std::atomic<int> serviceFd{-1};
	std::atomic<int> serviceExtraFd{-1};
	std::vector<int> clients;
	pthread_t thread{};
	bool hasThread = false;
	std::atomic<bool> stop{false};
	std::atomic<bool> joinClaimed{false};

	~Port()
	{
		auto drop = [](int fd) {
			if (fd >= 0)
				::close(fd);
		};
		drop(listenFd);
		drop(serviceFd.load());
		drop(serviceExtraFd.load());
		for (int fd : clients)
			drop(fd);
		drop(wakeFd);
		drop(epollFd);
		drop(eventFd);
	}
};

struct Registry {
	std::mutex mu;
	int32_t next = 1;
	bool seeded = false;
	kanso::IdTable<Port> ports;
};

// fork() copies this registry, including a mutex locked by a thread that
// does not exist in the child and a map that thread may have been
// updating. delete_port then walks a non-canonical node: general
// protection fault, error 0. The child installs an empty registry and
// does not delete the inherited one.
std::atomic<Registry*> gPorts{nullptr};

void
AbandonPortsInChild()
{
	Registry* fresh = new (std::nothrow) Registry();
	if (fresh == nullptr)
		return;
	gPorts.store(fresh, std::memory_order_release);
}

void
EnsurePorts()
{
	if (gPorts.load(std::memory_order_acquire) != nullptr)
		return;
	static std::mutex initMu;
	std::lock_guard<std::mutex> lock(initMu);
	if (gPorts.load(std::memory_order_relaxed) != nullptr)
		return;
	// glibc registers its malloc handler first. Child handlers run in
	// registration order, so this one may allocate.
	pthread_atfork(nullptr, nullptr, AbandonPortsInChild);
	gPorts.store(new Registry(), std::memory_order_release);
}

Registry&
Reg()
{
	EnsurePorts();
	return *gPorts.load(std::memory_order_acquire);
}

struct PortsEarly {
	PortsEarly() { EnsurePorts(); }
} gPortsEarly;

int
FutexWait(std::atomic<uint32_t>* addr, uint32_t expected, const kanso::Deadline& deadline)
{
	int op = FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG;
	const struct timespec* ts = nullptr;
	struct timespec abs;
	if (!deadline.IsInfinite()) {
		abs = deadline.AbsTimespec();
		ts = &abs;
		if (deadline.clock == CLOCK_REALTIME)
			op |= FUTEX_CLOCK_REALTIME;
	}
	if (::syscall(SYS_futex, addr, op, expected, ts, nullptr,
			FUTEX_BITSET_MATCH_ANY) == 0)
		return 0;
	return errno;
}

void
FutexWake(std::atomic<uint32_t>* addr)
{
	::syscall(SYS_futex, addr, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1, nullptr,
		nullptr, 0);
}

void
WakeOne(WaitQueue& queue)
{
	if (queue.head == nullptr)
		return;
	Waiter* waiter = queue.head;
	queue.Remove(waiter);
	waiter->flag.store(1, std::memory_order_release);
	FutexWake(&waiter->flag);
}

void
WakeAll(WaitQueue& queue)
{
	while (queue.head != nullptr)
		WakeOne(queue);
}

// lock is held. On B_OK the waiter was removed by the waker. On any other
// status the waiter is no longer queued. Unlock goes through `lock` so the
// unique_lock stays in sync with the mutex.
status_t
Wait(std::unique_lock<std::mutex>& lock, WaitQueue& queue,
	const kanso::Deadline& deadline, uint32 flags)
{
	if (deadline.IsPoll())
		return B_WOULD_BLOCK;

	Waiter self;
	queue.Enqueue(&self);
	for (;;) {
		if (self.flag.load(std::memory_order_acquire) != 0)
			return B_OK;
		if (deadline.Expired()) {
			queue.Remove(&self);
			return B_TIMED_OUT;
		}

		lock.unlock();
		int err = FutexWait(&self.flag, 0, deadline);
		lock.lock();

		if (self.flag.load(std::memory_order_acquire) != 0)
			return B_OK;
		if (err == EINTR
			&& (flags & (B_CAN_INTERRUPT | B_KILL_CAN_INTERRUPT)) != 0) {
			queue.Remove(&self);
			return B_INTERRUPTED;
		}
		if (err == ETIMEDOUT) {
			queue.Remove(&self);
			return B_TIMED_OUT;
		}
		// EAGAIN, restarted EINTR, or a spurious wake: try again.
	}
}

void
CopyName(char* dest, const char* src)
{
	if (src == nullptr)
		src = "unnamed port";
	size_t i = 0;
	for (; i + 1 < B_OS_NAME_LENGTH && src[i] != '\0'; ++i)
		dest[i] = src[i];
	dest[i] = '\0';
}

void
SetReadable(Port& port)
{
	if (port.readable)
		return;
	uint64_t one = 1;
	for (;;) {
		ssize_t wrote = ::write(port.eventFd, &one, sizeof(one));
		if (wrote == static_cast<ssize_t>(sizeof(one)) || errno != EINTR)
			break;
	}
	port.readable = true;
}

void
SetUnreadable(Port& port)
{
	if (!port.readable)
		return;
	uint64_t value = 0;
	for (;;) {
		ssize_t got = ::read(port.eventFd, &value, sizeof(value));
		if (got >= 0 || errno != EINTR)
			break;
	}
	port.readable = false;
}

std::shared_ptr<Port>
Lookup(port_id id)
{
	if (id <= 0)
		return nullptr;
	return Reg().ports.Lookup(id);
}

bool
TeamExists(team_id team)
{
	if (team == kanso::Team())
		return true;
	if (team <= 0)
		return false;
	if (::kill(team, 0) == 0)
		return true;
	return errno == EPERM;
}

void
FillInfo(const Port& port, port_info* info)
{
	info->port = port.id;
	info->team = port.reportedTeam > 0 ? port.reportedTeam : port.owner;
	info->capacity = port.closed ? 0 : port.capacity;
	info->queue_count = static_cast<int32>(port.messages.size());
	info->total_count = port.totalCount;
	std::memcpy(info->name, port.name, B_OS_NAME_LENGTH);
}

status_t
MakePort(int32 capacity, const char* name, std::shared_ptr<Port>* out)
{
	auto port = std::make_shared<Port>();
	port->capacity = capacity;
	port->writeCount = capacity;
	port->owner = kanso::Team();
	CopyName(port->name, name);

	port->eventFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (port->eventFd < 0)
		return B_FROM_POSIX_ERROR(errno);
	port->wakeFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (port->wakeFd < 0)
		return B_FROM_POSIX_ERROR(errno);
	port->epollFd = ::epoll_create1(EPOLL_CLOEXEC);
	if (port->epollFd < 0)
		return B_FROM_POSIX_ERROR(errno);

	epoll_event event = {};
	event.events = EPOLLIN;
	event.data.fd = port->eventFd;
	if (::epoll_ctl(port->epollFd, EPOLL_CTL_ADD, port->eventFd, &event) != 0)
		return B_FROM_POSIX_ERROR(errno);

	*out = std::move(port);
	return B_OK;
}

ssize_t
CopyOut(const Message& message, int32* code, void* buffer, size_t bufferSize)
{
	if (code != nullptr)
		*code = message.code;
	size_t bytes = message.Size();
	if (bufferSize < bytes)
		bytes = bufferSize;
	if (bytes > 0 && buffer != nullptr) {
		const void* src = message.map != nullptr
			? message.map : static_cast<const void*>(message.bytes.data());
		std::memcpy(buffer, src, bytes);
	}
	return static_cast<ssize_t>(bytes);
}

// lock held. Returns with a message at the head, still queued.
status_t
WaitForMessage(Port& port, std::unique_lock<std::mutex>& lock,
	const kanso::Deadline& deadline, uint32 flags)
{
	if (port.deleted)
		return B_BAD_PORT_ID;
	if (port.closed && port.messages.empty())
		return B_BAD_PORT_ID;

	while (port.messages.empty()) {
		if (port.deleted || port.closed)
			return B_BAD_PORT_ID;
		if (deadline.IsPoll())
			return B_WOULD_BLOCK;
		status_t status = Wait(lock, port.readers, deadline, flags);
		if (port.deleted || (port.closed && port.messages.empty()))
			return B_BAD_PORT_ID;
		if (status != B_OK)
			return status;
	}
	return B_OK;
}

status_t
Enqueue(Port& port, Message&& incoming, uint32 flags, bigtime_t timeout)
{
	if (port.proxy)
		return B_BAD_PORT_ID;
	uint32 waitFlags = flags & ~kanso::ipc::kSendMemfdPayload;
	kanso::Deadline deadline = kanso::MakeDeadline(waitFlags, timeout);
	std::unique_lock<std::mutex> lock(port.mu);
	if (port.deleted || port.closed)
		return B_BAD_PORT_ID;

	if (port.writeCount <= 0) {
		if (deadline.IsPoll())
			return B_WOULD_BLOCK;
		port.writeCount--;
		status_t status = Wait(lock, port.writers, deadline, waitFlags);
		if (port.deleted || port.closed)
			return B_BAD_PORT_ID;
		if (status != B_OK) {
			port.writeCount++;
			return status;
		}
	} else {
		port.writeCount--;
	}

	bool wasEmpty = port.messages.empty();
	try {
		port.messages.push_back(std::move(incoming));
	} catch (const std::bad_alloc&) {
		port.writeCount++;
		WakeOne(port.writers);
		return B_NO_MEMORY;
	}
	if (wasEmpty)
		SetReadable(port);
	WakeOne(port.readers);
	return B_OK;
}

void
EpollAdd(Port& port, int fd)
{
	if (port.epollFd < 0 || fd < 0)
		return;
	epoll_event event = {};
	event.events = EPOLLIN;
	event.data.fd = fd;
	::epoll_ctl(port.epollFd, EPOLL_CTL_ADD, fd, &event);
}

void
EpollDel(Port& port, int fd)
{
	if (port.epollFd < 0 || fd < 0)
		return;
	::epoll_ctl(port.epollFd, EPOLL_CTL_DEL, fd, nullptr);
}

void
CloseTracked(Port& port, int fd)
{
	if (fd < 0)
		return;
	EpollDel(port, fd);
	::close(fd);
}

socklen_t
AbstractAddress(sockaddr_un* addr, const char* name)
{
	std::memset(addr, 0, sizeof(*addr));
	addr->sun_family = AF_UNIX;
	size_t max = sizeof(addr->sun_path) - 1;
	int n = std::snprintf(addr->sun_path + 1, max, "%s", name);
	if (n <= 0 || static_cast<size_t>(n) >= max)
		return 0;
	return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + n);
}

bool
UidOf(team_id team, uid_t* uid)
{
	if (team == kanso::Team()) {
		*uid = ::geteuid();
		return true;
	}
	if (team <= 0)
		return false;
	char path[64];
	std::snprintf(path, sizeof(path), "/proc/%d/status", static_cast<int>(team));
	FILE* file = std::fopen(path, "re");
	if (file == nullptr)
		return false;
	char line[256];
	bool found = false;
	while (std::fgets(line, sizeof(line), file) != nullptr) {
		unsigned real = 0;
		unsigned eff = 0;
		if (std::sscanf(line, "Uid: %u %u", &real, &eff) == 2) {
			*uid = eff;
			found = true;
			break;
		}
	}
	std::fclose(file);
	return found;
}

void
PrepareSocket(int fd)
{
	int one = 1;
	::setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof(one));
	int buf = 512 * 1024;
	::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
	::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof(buf));
	int flags = ::fcntl(fd, F_GETFL, 0);
	if (flags >= 0)
		::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int
BindAbstract(const char* name)
{
	int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	sockaddr_un addr;
	socklen_t len = AbstractAddress(&addr, name);
	if (len == 0) {
		::close(fd);
		errno = EINVAL;
		return -1;
	}
	if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0
		|| ::listen(fd, 64) != 0) {
		int err = errno;
		::close(fd);
		errno = err;
		return -1;
	}
	PrepareSocket(fd);
	return fd;
}

struct WireHeader {
	int32_t code;
	uint32_t flags;
};

// team is the server's team id. A client inside a jail cannot see the
// server's pid through SO_PEERCRED (it reads 0) and uses this instead.
struct ServiceHello {
	uint32_t magic;
	int32_t port;
	int32_t team;
};

// The uid of the session on the glass, from the file PID 1 writes, or
// (uid_t)-1 when there is none.
uid_t
ActiveSessionUid()
{
	int fd = ::open("/run/kanso/active-uid", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return static_cast<uid_t>(-1);
	char buf[16];
	ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
	::close(fd);
	if (n <= 0)
		return static_cast<uid_t>(-1);
	buf[n] = '\0';
	char* end = nullptr;
	unsigned long value = std::strtoul(buf, &end, 10);
	if (end == buf || value == 0 || value > 0xfffffffeul)
		return static_cast<uid_t>(-1);
	return static_cast<uid_t>(value);
}

// Port traffic crosses uids in two directions only. A session process
// talks to machine services, which run as uid 0. A machine service talks
// to the session on the glass. uid 0 is accepted everywhere: root can
// read any process anyway.
bool
PeerAllowed(uid_t peer)
{
	uid_t self = ::geteuid();
	if (peer == self || peer == 0)
		return true;
	return self == 0 && peer == ActiveSessionUid();
}

// Where find_port looks after the caller's own uid.
uid_t
FallbackServiceUid()
{
	if (::geteuid() != 0)
		return 0;
	return ActiveSessionUid();
}

bool
PeerUidOk(int fd, ucred* cred)
{
	std::memset(cred, 0, sizeof(*cred));
	socklen_t len = sizeof(*cred);
	if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, cred, &len) != 0)
		return false;
	return PeerAllowed(cred->uid);
}

int
AcceptClient(Port& port, int from, bool service)
{
	int fd = ::accept4(from, nullptr, nullptr, SOCK_CLOEXEC);
	if (fd < 0)
		return -1;
	ucred cred;
	if (!PeerUidOk(fd, &cred)) {
		::close(fd);
		return -1;
	}
	PrepareSocket(fd);
	if (service) {
		ServiceHello hello;
		hello.magic = kServiceHelloMagic;
		hello.port = port.id;
		hello.team = kanso::Team();
		// The hello is 8 bytes. A blocking send would be fine; the socket is
		// nonblocking, so retry a short EAGAIN rather than dropping the client.
		for (;;) {
			ssize_t n = ::send(fd, &hello, sizeof(hello), MSG_NOSIGNAL);
			if (n == static_cast<ssize_t>(sizeof(hello)))
				break;
			if (n < 0 && errno == EINTR)
				continue;
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
				pollfd pfd;
				pfd.fd = fd;
				pfd.events = POLLOUT;
				pfd.revents = 0;
				if (::poll(&pfd, 1, 200) > 0)
					continue;
			}
			::close(fd);
			return -1;
		}
	}
	EpollAdd(port, fd);
	port.clients.push_back(fd);
	return fd;
}

void
DropClient(Port& port, int fd)
{
	EpollDel(port, fd);
	::close(fd);
	for (size_t i = 0; i < port.clients.size(); ++i) {
		if (port.clients[i] == fd) {
			port.clients.erase(port.clients.begin() + static_cast<std::ptrdiff_t>(i));
			break;
		}
	}
}

bool
TakeControl(msghdr& msg, Message* out, bool* badUid)
{
	*badUid = false;
	for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
			cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS
			&& cmsg->cmsg_len >= CMSG_LEN(sizeof(ucred))) {
			ucred cred;
			std::memcpy(&cred, CMSG_DATA(cmsg), sizeof(cred));
			if (!PeerAllowed(cred.uid)) {
				*badUid = true;
				return false;
			}
			out->sender = cred.uid;
			out->senderGroup = cred.gid;
			out->senderTeam = cred.pid;
		} else if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
			size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
			size_t count = bytes / sizeof(int);
			int* raw = reinterpret_cast<int*>(CMSG_DATA(cmsg));
			for (size_t i = 0; i < count; ++i)
				out->fds.push_back(raw[i]);
		}
	}
	return true;
}

// One SEQPACKET. Returns false with *hangup when the client is done.
bool
RecvPacket(int fd, Message* out, bool* hangup)
{
	*hangup = false;
	std::vector<uint8_t> buf(sizeof(WireHeader) + kMaxMessageSize);
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(ucred))
		+ CMSG_SPACE(sizeof(int) * 8)];
	iovec iov;
	iov.iov_base = buf.data();
	iov.iov_len = buf.size();
	msghdr msg;
	std::memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);

	ssize_t n = ::recvmsg(fd, &msg, 0);
	if (n == 0) {
		*hangup = true;
		return false;
	}
	if (n < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			return false;
		*hangup = true;
		return false;
	}
	bool badUid = false;
	if (!TakeControl(msg, out, &badUid) || (msg.msg_flags & MSG_CTRUNC) != 0) {
		*hangup = badUid || (msg.msg_flags & MSG_CTRUNC) != 0;
		return false;
	}
	if ((msg.msg_flags & MSG_TRUNC) != 0 || n < static_cast<ssize_t>(sizeof(WireHeader)))
		return false;

	WireHeader header;
	std::memcpy(&header, buf.data(), sizeof(header));
	out->code = header.code;
	size_t payload = static_cast<size_t>(n) - sizeof(header);
	if ((header.flags & kWireMemfd) != 0) {
		if (out->fds.empty())
			return false;
		int memfd = out->fds.front();
		out->fds.erase(out->fds.begin());
		struct stat st;
		if (::fstat(memfd, &st) != 0 || st.st_size < 0
			|| static_cast<size_t>(st.st_size) > kMaxMemfdMessageSize) {
			::close(memfd);
			return false;
		}
		if (st.st_size == 0) {
			::close(memfd);
			return true;
		}
		void* mapped = ::mmap(nullptr, static_cast<size_t>(st.st_size),
			PROT_READ, MAP_PRIVATE, memfd, 0);
		if (mapped == MAP_FAILED) {
			::close(memfd);
			return false;
		}
		out->memfd = memfd;
		out->map = mapped;
		out->mapLen = static_cast<size_t>(st.st_size);
		return true;
	}
	if (payload > 0) {
		out->bytes.resize(payload);
		std::memcpy(out->bytes.data(), buf.data() + sizeof(header), payload);
	}
	return true;
}

// The listener reads a client socket only while the queue has a free
// slot. Otherwise the packets wait in the socket, the sender's sendmsg
// blocks until its own deadline, and no message is ever dropped: the
// write_port contract. Returns true when the queue is full; the listener
// is then parked until a reader frees a slot.
bool
ParkWhenFull(Port& port)
{
	std::lock_guard<std::mutex> lock(port.mu);
	port.listenerParked = port.writeCount <= 0;
	return port.listenerParked;
}

// Called by a reader with port.mu held, after it freed a slot. Returns
// true when the listener is parked and must be woken.
bool
UnparkListener(Port& port)
{
	if (!port.listenerParked)
		return false;
	port.listenerParked = false;
	return true;
}

void
WakeListener(Port& port)
{
	if (port.wakeFd < 0)
		return;
	uint64_t one = 1;
	ssize_t wrote = ::write(port.wakeFd, &one, sizeof(one));
	(void)wrote;
}

void
Listen(Port& port)
{
	// A packet read when a local writer took the last free slot first.
	// It is queued before anything else is read.
	Message held;
	bool holding = false;
	for (;;) {
		if (port.stop.load(std::memory_order_acquire))
			return;
		if (holding) {
			status_t status = Enqueue(port, std::move(held), B_RELATIVE_TIMEOUT, 0);
			if (status == B_BAD_PORT_ID)
				return;
			if (status == B_OK) {
				holding = false;
				held = Message();
			}
		}
		bool parked = ParkWhenFull(port);

		pollfd pfds[4 + kMaxClients];
		int slots = 0;
		pfds[slots].fd = port.wakeFd;
		pfds[slots].events = POLLIN;
		pfds[slots].revents = 0;
		int wakeSlot = slots++;
		int listenSlot = -1;
		if (port.listenFd >= 0) {
			pfds[slots].fd = port.listenFd;
			pfds[slots].events = POLLIN;
			pfds[slots].revents = 0;
			listenSlot = slots++;
		}
		int serviceSlot = -1;
		int serviceFd = port.serviceFd.load(std::memory_order_acquire);
		if (serviceFd >= 0) {
			pfds[slots].fd = serviceFd;
			pfds[slots].events = POLLIN;
			pfds[slots].revents = 0;
			serviceSlot = slots++;
		}
		int serviceExtraSlot = -1;
		int serviceExtraFd = port.serviceExtraFd.load(std::memory_order_acquire);
		if (serviceExtraFd >= 0) {
			pfds[slots].fd = serviceExtraFd;
			pfds[slots].events = POLLIN;
			pfds[slots].revents = 0;
			serviceExtraSlot = slots++;
		}
		int clientBase = slots;
		size_t clientCount = parked ? 0 : port.clients.size();
		if (clientCount > kMaxClients)
			clientCount = kMaxClients;
		for (size_t i = 0; i < clientCount; ++i) {
			pfds[slots].fd = port.clients[i];
			pfds[slots].events = POLLIN;
			pfds[slots].revents = 0;
			++slots;
		}

		int pr = ::poll(pfds, static_cast<nfds_t>(slots), -1);
		if (pr < 0 && errno == EINTR)
			continue;
		if (port.stop.load(std::memory_order_acquire))
			return;
		if (pr < 0)
			continue;

		if ((pfds[wakeSlot].revents & POLLIN) != 0) {
			uint64_t value = 0;
			::read(port.wakeFd, &value, sizeof(value));
			if (port.stop.load(std::memory_order_acquire))
				return;
		}
		if (listenSlot >= 0 && (pfds[listenSlot].revents & POLLIN) != 0
			&& port.clients.size() < kMaxClients)
			AcceptClient(port, port.listenFd, false);
		if (serviceSlot >= 0 && (pfds[serviceSlot].revents & POLLIN) != 0
			&& port.clients.size() < kMaxClients)
			AcceptClient(port, serviceFd, true);
		if (serviceExtraSlot >= 0
			&& (pfds[serviceExtraSlot].revents & POLLIN) != 0
			&& port.clients.size() < kMaxClients)
			AcceptClient(port, serviceExtraFd, true);

		for (int i = 0; i < static_cast<int>(clientCount) && !holding; ++i) {
			short rev = pfds[clientBase + i].revents;
			int fd = pfds[clientBase + i].fd;
			if ((rev & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (rev & POLLIN) == 0) {
				DropClient(port, fd);
				continue;
			}
			if ((rev & POLLIN) == 0)
				continue;
			Message message;
			bool hangup = false;
			bool got = false;
			try {
				got = RecvPacket(fd, &message, &hangup);
			} catch (const std::bad_alloc&) {
				got = false;
			}
			if (hangup)
				DropClient(port, fd);
			if (!got)
				continue;
			if (message.senderTeam < 0) {
				ucred cred;
				if (PeerUidOk(fd, &cred)) {
					message.sender = cred.uid;
					message.senderGroup = cred.gid;
					message.senderTeam = cred.pid;
				}
			}
			// Waiting here would stop this thread from accepting the service
			// name, so find_port would never receive ServiceHello. A slot
			// taken by a local writer meanwhile leaves the packet held; it
			// goes in first once a reader frees a slot.
			status_t status = Enqueue(port, std::move(message),
				B_RELATIVE_TIMEOUT, 0);
			if (status == B_BAD_PORT_ID)
				return;
			if (status == B_WOULD_BLOCK) {
				held = std::move(message);
				holding = true;
				ParkWhenFull(port);
			}
		}
	}
}

void*
ListenMain(void* arg)
{
	std::unique_ptr<std::shared_ptr<Port>> holder(
		static_cast<std::shared_ptr<Port>*>(arg));
	std::shared_ptr<Port> port = *holder;
	holder.reset();
	Listen(*port);
	return nullptr;
}

status_t
StartListener(const std::shared_ptr<Port>& port)
{
	char name[64];
	std::snprintf(name, sizeof(name), "kanso/%u/%d/%d",
		static_cast<unsigned>(::geteuid()), static_cast<int>(kanso::Team()),
		static_cast<int>(port->id));
	int fd = BindAbstract(name);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	port->listenFd = fd;
	EpollAdd(*port, fd);

	auto* holder = new std::shared_ptr<Port>(port);
	int rc = ::pthread_create(&port->thread, nullptr, ListenMain, holder);
	if (rc != 0) {
		delete holder;
		return B_FROM_POSIX_ERROR(rc);
	}
	port->hasThread = true;
	return B_OK;
}

void
StopListener(Port& port)
{
	port.stop.store(true, std::memory_order_release);
	if (port.wakeFd >= 0) {
		uint64_t one = 1;
		ssize_t wrote = ::write(port.wakeFd, &one, sizeof(one));
		(void)wrote;
	}
	bool expected = false;
	if (port.hasThread
		&& port.joinClaimed.compare_exchange_strong(expected, true))
		::pthread_join(port.thread, nullptr);

	// After the listener has exited, steal the fds under the port lock.
	// publish checks closed/deleted/stop under the same lock before it
	// stores serviceFd and epoll_ctl's it, so it cannot arm a closed fd
	// or replace one this thread is about to close.
	int listenFd = -1;
	int serviceFd = -1;
	int serviceExtraFd = -1;
	std::vector<int> clients;
	{
		std::lock_guard<std::mutex> lock(port.mu);
		listenFd = port.listenFd;
		port.listenFd = -1;
		serviceFd = port.serviceFd.exchange(-1, std::memory_order_acq_rel);
		serviceExtraFd = port.serviceExtraFd.exchange(-1,
			std::memory_order_acq_rel);
		clients.swap(port.clients);
	}
	CloseTracked(port, listenFd);
	CloseTracked(port, serviceFd);
	CloseTracked(port, serviceExtraFd);
	for (int fd : clients)
		CloseTracked(port, fd);
}

struct Conn {
	int fd = -1;
	std::mutex mu;
	~Conn()
	{
		if (fd >= 0)
			::close(fd);
	}
};

struct CacheKey {
	team_id team;
	port_id port;
	bool operator==(const CacheKey& other) const
	{
		return team == other.team && port == other.port;
	}
};

struct CacheKeyHash {
	size_t operator()(const CacheKey& key) const
	{
		uint64_t mixed = (static_cast<uint64_t>(static_cast<uint32_t>(key.team)) << 32)
			^ static_cast<uint32_t>(key.port);
		return std::hash<uint64_t>{}(mixed);
	}
};

struct ConnCache {
	std::mutex mu;
	std::list<std::pair<CacheKey, std::shared_ptr<Conn>>> order;
	std::unordered_map<CacheKey, decltype(order)::iterator, CacheKeyHash> byKey;
};

ConnCache&
Cache()
{
	static ConnCache cache;
	return cache;
}

void
CacheDrop(team_id team, port_id port)
{
	ConnCache& cache = Cache();
	std::lock_guard<std::mutex> lock(cache.mu);
	CacheKey key{team, port};
	auto it = cache.byKey.find(key);
	if (it == cache.byKey.end())
		return;
	cache.order.erase(it->second);
	cache.byKey.erase(it);
}

void
CacheStore(team_id team, port_id port, const std::shared_ptr<Conn>& conn)
{
	ConnCache& cache = Cache();
	std::lock_guard<std::mutex> lock(cache.mu);
	CacheKey key{team, port};
	auto it = cache.byKey.find(key);
	if (it != cache.byKey.end()) {
		it->second->second = conn;
		cache.order.splice(cache.order.begin(), cache.order, it->second);
		return;
	}
	cache.order.emplace_front(key, conn);
	cache.byKey.emplace(key, cache.order.begin());
	while (cache.order.size() > kConnCacheMax) {
		CacheKey old = cache.order.back().first;
		cache.byKey.erase(old);
		cache.order.pop_back();
	}
}

std::shared_ptr<Conn>
CacheFind(team_id team, port_id port)
{
	ConnCache& cache = Cache();
	std::lock_guard<std::mutex> lock(cache.mu);
	auto it = cache.byKey.find(CacheKey{team, port});
	if (it == cache.byKey.end())
		return nullptr;
	cache.order.splice(cache.order.begin(), cache.order, it->second);
	return it->second->second;
}

status_t
ConnectNamed(const char* name, const kanso::Deadline& deadline,
	std::shared_ptr<Conn>* out)
{
	sockaddr_un addr;
	socklen_t len = AbstractAddress(&addr, name);
	if (len == 0)
		return B_BAD_VALUE;

	int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	PrepareSocket(fd);
	int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), len);
	if (rc != 0 && errno != EINPROGRESS) {
		int err = errno;
		::close(fd);
		if (err == ECONNREFUSED || err == ENOENT || err == ECONNRESET)
			return B_BAD_PORT_ID;
		return B_FROM_POSIX_ERROR(err);
	}
	if (rc != 0) {
		if (deadline.IsPoll()) {
			::close(fd);
			return B_WOULD_BLOCK;
		}
		pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		int pr = ::poll(&pfd, 1, deadline.RemainingMillis());
		if (pr == 0) {
			::close(fd);
			return B_TIMED_OUT;
		}
		if (pr < 0) {
			int err = errno;
			::close(fd);
			return B_FROM_POSIX_ERROR(err);
		}
		int soerr = 0;
		socklen_t slen = sizeof(soerr);
		::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen);
		if (soerr != 0) {
			::close(fd);
			if (soerr == ECONNREFUSED || soerr == ENOENT || soerr == ECONNRESET)
				return B_BAD_PORT_ID;
			return B_FROM_POSIX_ERROR(soerr);
		}
	}
	auto conn = std::make_shared<Conn>();
	conn->fd = fd;
	*out = std::move(conn);
	return B_OK;
}

status_t
ConnectTo(team_id team, port_id port, uid_t uid, const kanso::Deadline& deadline,
	std::shared_ptr<Conn>* out)
{
	char name[64];
	std::snprintf(name, sizeof(name), "kanso/%u/%d/%d",
		static_cast<unsigned>(uid), static_cast<int>(team),
		static_cast<int>(port));
	return ConnectNamed(name, deadline, out);
}

status_t
SendOn(Conn& conn, int32 code, const void* data, size_t size, uint32 flags,
	const kanso::Deadline& deadline, const int* fds, size_t fdCount)
{
	bool memfd = (flags & kanso::ipc::kSendMemfdPayload) != 0;
	if (memfd && (fds == nullptr || fdCount != 1))
		return B_BAD_VALUE;
	if (!memfd && size > kMaxMessageSize)
		return B_BAD_VALUE;
	if (memfd) {
		// The receiver drops a memfd over the cap without a reply, so refuse
		// it here, where the sender sees the error.
		struct stat st;
		if (::fstat(fds[0], &st) != 0)
			return B_FROM_POSIX_ERROR(errno);
		if (st.st_size < 0
			|| static_cast<size_t>(st.st_size) > kMaxMemfdMessageSize)
			return B_BAD_VALUE;
	}
	if (fdCount > 8)
		return B_BAD_VALUE;

	WireHeader header;
	header.code = code;
	header.flags = memfd ? kWireMemfd : 0;
	iovec iov[2];
	iov[0].iov_base = &header;
	iov[0].iov_len = sizeof(header);
	int iovlen = 1;
	if (!memfd && size > 0) {
		iov[1].iov_base = const_cast<void*>(data);
		iov[1].iov_len = size;
		iovlen = 2;
	}

	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 8)];
	std::lock_guard<std::mutex> lock(conn.mu);
	for (;;) {
		msghdr msg;
		std::memset(&msg, 0, sizeof(msg));
		msg.msg_iov = iov;
		msg.msg_iovlen = iovlen;
		if (fdCount > 0 && fds != nullptr) {
			msg.msg_control = control;
			msg.msg_controllen = CMSG_SPACE(sizeof(int) * fdCount);
			cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
			cmsg->cmsg_level = SOL_SOCKET;
			cmsg->cmsg_type = SCM_RIGHTS;
			cmsg->cmsg_len = CMSG_LEN(sizeof(int) * fdCount);
			std::memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * fdCount);
		}
		ssize_t n = ::sendmsg(conn.fd, &msg, MSG_NOSIGNAL);
		if (n >= 0)
			return B_OK;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			if (deadline.IsPoll())
				return B_WOULD_BLOCK;
			if (deadline.Expired())
				return B_TIMED_OUT;
			pollfd pfd;
			pfd.fd = conn.fd;
			pfd.events = POLLOUT;
			pfd.revents = 0;
			int pr = ::poll(&pfd, 1, deadline.RemainingMillis());
			if (pr == 0)
				return B_TIMED_OUT;
			if (pr < 0 && errno == EINTR)
				continue;
			if (pr < 0)
				return B_FROM_POSIX_ERROR(errno);
			continue;
		}
		if (errno == EPIPE || errno == ECONNRESET || errno == ECONNREFUSED
			|| errno == ENOENT)
			return B_BAD_PORT_ID;
		if (errno == EMSGSIZE)
			return B_BAD_VALUE;
		return B_FROM_POSIX_ERROR(errno);
	}
}

// Connects to (team, port). The socket name holds the owner's uid, read
// from /proc. Inside a jail a host team is not in /proc: its owner is
// this account or a machine service (uid 0), the only pairs PeerAllowed
// admits, so both are tried.
status_t
ConnectRemote(team_id team, port_id port, kanso::Deadline& deadline,
	std::shared_ptr<Conn>* conn)
{
	uid_t uid = 0;
	if (UidOf(team, &uid))
		return ConnectTo(team, port, uid, deadline, conn);
	const char* gate = std::getenv("KANSO_GATE");
	if (gate == nullptr || gate[0] == '\0')
		return B_BAD_PORT_ID;
	status_t status = ConnectTo(team, port, ::geteuid(), deadline, conn);
	if (status != B_BAD_PORT_ID)
		return status;
	return ConnectTo(team, port, 0, deadline, conn);
}

status_t
RemoteSend(team_id team, port_id port, int32 code, const void* data, size_t size,
	uint32 flags, bigtime_t timeout, const int* fds, size_t fdCount)
{
	kanso::Deadline deadline = kanso::MakeDeadline(
		flags & ~kanso::ipc::kSendMemfdPayload, timeout);

	for (int attempt = 0; attempt < 2; ++attempt) {
		std::shared_ptr<Conn> conn = CacheFind(team, port);
		status_t status = B_OK;
		if (conn == nullptr) {
			status = ConnectRemote(team, port, deadline, &conn);
			if (status != B_OK)
				return status;
			CacheStore(team, port, conn);
		}
		status = SendOn(*conn, code, data, size, flags, deadline, fds, fdCount);
		if (status != B_BAD_PORT_ID || attempt == 1)
			return status;
		CacheDrop(team, port);
	}
	return B_BAD_PORT_ID;
}

status_t
MapMemfd(int fd, std::vector<uint8_t>* out)
{
	struct stat st;
	if (::fstat(fd, &st) != 0)
		return B_FROM_POSIX_ERROR(errno);
	if (st.st_size < 0
		|| static_cast<size_t>(st.st_size) > kMaxMemfdMessageSize)
		return B_BAD_VALUE;
	if (st.st_size == 0) {
		out->clear();
		return B_OK;
	}
	void* mapped = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ,
		MAP_PRIVATE, fd, 0);
	if (mapped == MAP_FAILED)
		return B_FROM_POSIX_ERROR(errno);
	try {
		out->resize(static_cast<size_t>(st.st_size));
	} catch (const std::bad_alloc&) {
		::munmap(mapped, static_cast<size_t>(st.st_size));
		return B_NO_MEMORY;
	}
	std::memcpy(out->data(), mapped, static_cast<size_t>(st.st_size));
	::munmap(mapped, static_cast<size_t>(st.st_size));
	return B_OK;
}

}  // namespace

namespace kanso {
namespace ipc {

int
PortEpollFd(port_id id)
{
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr)
		return -1;
	return port->epollFd;
}

}  // namespace ipc
}  // namespace kanso

extern "C" port_id
create_port(int32 capacity, const char* name)
{
	if (capacity < 1 || capacity > kMaxQueueLength)
		return B_BAD_VALUE;

	std::shared_ptr<Port> port;
	status_t made = MakePort(capacity, name, &port);
	if (made != B_OK)
		return made;

	Registry& registry = Reg();
	std::lock_guard<std::mutex> lock(registry.mu);
	if (!registry.seeded) {
		uint32_t randomId = 1;
		::syscall(SYS_getrandom, &randomId, sizeof(randomId), 0);
		int32_t next = static_cast<int32_t>((randomId % 2000000000u) + 1);
		if (next <= 0)
			next = 1;
		registry.next = next;
		registry.seeded = true;
	}
	if (registry.ports.Count() >= static_cast<size_t>(kMaxPorts))
		return B_NO_MORE_PORTS;

	for (;;) {
		int32_t id = registry.next;
		registry.next = registry.next == INT32_MAX ? 1 : registry.next + 1;
		port->id = id;
		if (registry.ports.AddWithId(id, port)) {
			status_t started = StartListener(port);
			if (started != B_OK) {
				registry.ports.Remove(id);
				return started;
			}
			return id;
		}
	}
}

extern "C" status_t
close_port(port_id id)
{
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr)
		return B_BAD_PORT_ID;

	{
		std::lock_guard<std::mutex> lock(port->mu);
		if (port->deleted || port->proxy)
			return B_BAD_PORT_ID;
		port->closed = true;
		port->capacity = 0;
		WakeAll(port->readers);
		WakeAll(port->writers);
	}
	StopListener(*port);
	return B_OK;
}

extern "C" status_t
delete_port(port_id id)
{
	std::shared_ptr<Port> port = Reg().ports.Remove(id);
	if (port == nullptr)
		return B_BAD_PORT_ID;

	{
		std::lock_guard<std::mutex> lock(port->mu);
		port->deleted = true;
		port->closed = true;
		WakeAll(port->readers);
		WakeAll(port->writers);
	}
	StopListener(*port);
	return B_OK;
}

extern "C" status_t
write_port_etc(port_id id, int32 code, const void* buffer, size_t bufferSize,
	uint32 flags, bigtime_t timeout)
{
	if (id < 0)
		return B_BAD_PORT_ID;
	if ((buffer == nullptr && bufferSize > 0) || bufferSize > kMaxMessageSize)
		return B_BAD_VALUE;

	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr || port->proxy)
		return B_BAD_PORT_ID;

	Message message;
	message.code = code;
	message.sender = ::geteuid();
	message.senderGroup = ::getegid();
	message.senderTeam = kanso::Team();
	try {
		if (bufferSize > 0) {
			message.bytes.resize(bufferSize);
			std::memcpy(message.bytes.data(), buffer, bufferSize);
		}
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
	return Enqueue(*port, std::move(message), flags, timeout);
}

extern "C" status_t
write_port(port_id id, int32 code, const void* buffer, size_t bufferSize)
{
	return write_port_etc(id, code, buffer, bufferSize, 0, 0);
}

extern "C" ssize_t
read_port_etc(port_id id, int32* code, void* buffer, size_t bufferSize,
	uint32 flags, bigtime_t timeout)
{
	if (id < 0)
		return B_BAD_PORT_ID;
	if ((buffer == nullptr && bufferSize > 0) || timeout < 0)
		return B_BAD_VALUE;

	bool peek = (flags & kPeekPortMessage) != 0;
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr || port->proxy)
		return B_BAD_PORT_ID;

	kanso::Deadline deadline = kanso::MakeDeadline(flags, timeout);
	std::unique_lock<std::mutex> lock(port->mu);

	status_t status = WaitForMessage(*port, lock, deadline, flags);
	if (status != B_OK)
		return status;

	if (peek) {
		ssize_t copied = CopyOut(port->messages.front(), code, buffer, bufferSize);
		WakeOne(port->readers);
		return copied;
	}

	Message message = std::move(port->messages.front());
	port->messages.pop_front();
	port->totalCount++;
	port->writeCount++;
	if (port->messages.empty())
		SetUnreadable(*port);
	WakeOne(port->writers);
	bool wakeListener = UnparkListener(*port);
	lock.unlock();
	if (wakeListener)
		WakeListener(*port);
	return CopyOut(message, code, buffer, bufferSize);
}

extern "C" ssize_t
read_port(port_id id, int32* code, void* buffer, size_t bufferSize)
{
	return read_port_etc(id, code, buffer, bufferSize, 0, 0);
}

extern "C" status_t
_get_port_message_info_etc(port_id id, port_message_info* info, size_t infoSize,
	uint32 flags, bigtime_t timeout)
{
	if (info == nullptr || infoSize != sizeof(port_message_info))
		return B_BAD_VALUE;
	if (id < 0)
		return B_BAD_PORT_ID;

	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr || port->proxy)
		return B_BAD_PORT_ID;

	kanso::Deadline deadline = kanso::MakeDeadline(flags, timeout);
	std::unique_lock<std::mutex> lock(port->mu);
	status_t status = WaitForMessage(*port, lock, deadline, flags);
	if (status != B_OK)
		return status;

	const Message& head = port->messages.front();
	info->size = head.Size();
	info->sender = head.sender;
	info->sender_group = head.senderGroup;
	info->sender_team = head.senderTeam;
	// Kernel notifies one reader: we looked, but did not take the message.
	WakeOne(port->readers);
	return B_OK;
}

extern "C" ssize_t
port_buffer_size_etc(port_id id, uint32 flags, bigtime_t timeout)
{
	port_message_info info;
	status_t status = _get_port_message_info_etc(id, &info, sizeof(info), flags,
		timeout);
	if (status != B_OK)
		return status;
	return static_cast<ssize_t>(info.size);
}

extern "C" ssize_t
port_buffer_size(port_id id)
{
	return port_buffer_size_etc(id, 0, 0);
}

extern "C" ssize_t
port_count(port_id id)
{
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr || port->proxy)
		return B_BAD_PORT_ID;
	std::lock_guard<std::mutex> lock(port->mu);
	if (port->deleted)
		return B_BAD_PORT_ID;
	return static_cast<ssize_t>(port->messages.size());
}

extern "C" status_t
_get_port_info(port_id id, port_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(port_info))
		return B_BAD_VALUE;
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr)
		return B_BAD_PORT_ID;
	std::lock_guard<std::mutex> lock(port->mu);
	if (port->deleted)
		return B_BAD_PORT_ID;
	FillInfo(*port, info);
	return B_OK;
}

extern "C" status_t
_get_next_port_info(team_id team, int32* cookie, port_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(port_info) || cookie == nullptr
		|| team < 0)
		return B_BAD_VALUE;

	team_id self = kanso::Team();
	if (team != 0 && team != self) {
		if (!TeamExists(team))
			return B_BAD_TEAM_ID;
		return B_BAD_PORT_ID;
	}

	int32 seen = 0;
	int32 want = *cookie;
	int32_t cursor = 0;
	while (std::shared_ptr<Port> port = Reg().ports.NextAfter(&cursor)) {
		std::lock_guard<std::mutex> lock(port->mu);
		if (port->deleted || port->closed || port->proxy)
			continue;
		if (seen == want) {
			FillInfo(*port, info);
			*cookie = seen + 1;
			return B_OK;
		}
		++seen;
	}
	return B_BAD_PORT_ID;
}

extern "C" status_t
set_port_owner(port_id id, team_id team)
{
	if (id < 0)
		return B_BAD_PORT_ID;
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr)
		return B_BAD_PORT_ID;

	std::lock_guard<std::mutex> lock(port->mu);
	if (port->deleted)
		return B_BAD_PORT_ID;
	if (team == port->owner || team == B_CURRENT_TEAM)
		return B_OK;
	if (team < 0)
		return B_BAD_TEAM_ID;
	// Ports die with the process. There is no cross-team transfer.
	return B_NOT_SUPPORTED;
}

namespace kanso {
namespace ipc {

status_t
SendToPort(team_id team, port_id port, int32 code, const void* data, size_t size,
	uint32 flags, bigtime_t timeout, const int* fds, size_t fdCount)
{
	if (port <= 0)
		return B_BAD_PORT_ID;
	if (data == nullptr && size > 0)
		return B_BAD_VALUE;
	if (size > kMaxMessageSize)
		return B_BAD_VALUE;

	const bool local = team < 0 || team == B_CURRENT_TEAM || team == kanso::Team();
	uint32 waitFlags = flags & ~kSendMemfdPayload;
	if (local) {
		if ((flags & kSendMemfdPayload) != 0) {
			if (fds == nullptr || fdCount != 1)
				return B_BAD_VALUE;
			std::vector<uint8_t> bytes;
			status_t status = MapMemfd(fds[0], &bytes);
			if (status != B_OK)
				return status;
			const void* body = bytes.empty() ? nullptr : bytes.data();
			return ::write_port_etc(port, code, body, bytes.size(), waitFlags,
				timeout);
		}
		if (fdCount == 0)
			return ::write_port_etc(port, code, data, size, waitFlags, timeout);
		if (fds == nullptr || fdCount > 8)
			return B_BAD_VALUE;

		std::shared_ptr<Port> localPort = Lookup(port);
		if (localPort == nullptr || localPort->proxy)
			return B_BAD_PORT_ID;

		Message message;
		message.code = code;
		message.sender = ::geteuid();
		message.senderGroup = ::getegid();
		message.senderTeam = kanso::Team();
		try {
			if (size > 0) {
				message.bytes.resize(size);
				std::memcpy(message.bytes.data(), data, size);
			}
			message.fds.reserve(fdCount);
			for (size_t i = 0; i < fdCount; ++i) {
				int duped = ::fcntl(fds[i], F_DUPFD_CLOEXEC, 0);
				if (duped < 0)
					return B_FROM_POSIX_ERROR(errno);
				message.fds.push_back(duped);
			}
		} catch (const std::bad_alloc&) {
			return B_NO_MEMORY;
		}
		return Enqueue(*localPort, std::move(message), waitFlags, timeout);
	}
	return RemoteSend(team, port, code, data, size, flags, timeout, fds, fdCount);
}

ssize_t
ReadPortWithFds(port_id id, int32* code, void* buffer, size_t bufferSize,
	uint32 flags, bigtime_t timeout, int* fdOut, size_t fdCapacity,
	size_t* fdCount)
{
	if (fdCount != nullptr)
		*fdCount = 0;
	if (id < 0)
		return B_BAD_PORT_ID;
	if ((buffer == nullptr && bufferSize > 0) || timeout < 0)
		return B_BAD_VALUE;

	bool peek = (flags & kPeekPortMessage) != 0;
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr || port->proxy)
		return B_BAD_PORT_ID;

	kanso::Deadline deadline = kanso::MakeDeadline(flags, timeout);
	std::unique_lock<std::mutex> lock(port->mu);

	status_t status = WaitForMessage(*port, lock, deadline, flags);
	if (status != B_OK)
		return status;

	if (peek) {
		ssize_t copied = CopyOut(port->messages.front(), code, buffer, bufferSize);
		WakeOne(port->readers);
		return copied;
	}

	Message message = std::move(port->messages.front());
	port->messages.pop_front();
	port->totalCount++;
	port->writeCount++;
	if (port->messages.empty())
		SetUnreadable(*port);
	WakeOne(port->writers);
	bool wakeListener = UnparkListener(*port);
	lock.unlock();
	if (wakeListener)
		WakeListener(*port);

	size_t have = message.fds.size();
	size_t keep = 0;
	if (fdOut != nullptr && fdCapacity > 0) {
		keep = have < fdCapacity ? have : fdCapacity;
		for (size_t i = 0; i < keep; ++i) {
			fdOut[i] = message.fds[i];
			message.fds[i] = -1;
		}
	}
	if (fdCount != nullptr)
		*fdCount = keep;
	return CopyOut(message, code, buffer, bufferSize);
}

bool
ProbePort(team_id team, port_id port)
{
	if (port <= 0)
		return false;
	if (team < 0 || team == B_CURRENT_TEAM || team == kanso::Team()) {
		std::shared_ptr<Port> local = Lookup(port);
		return local != nullptr && !local->proxy && !local->deleted;
	}
	std::shared_ptr<Conn> conn = CacheFind(team, port);
	if (conn != nullptr) {
		pollfd pfd;
		pfd.fd = conn->fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		int pr = ::poll(&pfd, 1, 0);
		if (pr >= 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0)
			return true;
		CacheDrop(team, port);
	}
	kanso::Deadline deadline;
	status_t status = ConnectRemote(team, port, deadline, &conn);
	if (status != B_OK)
		return false;
	CacheStore(team, port, conn);
	return true;
}

}  // namespace ipc
}  // namespace kanso

extern "C" status_t
kanso_publish_port(port_id id, const char* name)
{
	if (name == nullptr || name[0] == '\0' || std::strchr(name, '/') != nullptr)
		return B_BAD_VALUE;
	std::shared_ptr<Port> port = Lookup(id);
	if (port == nullptr || port->proxy)
		return B_BAD_PORT_ID;

	char path[96];
	std::snprintf(path, sizeof(path), "kanso/%u/service/%s",
		static_cast<unsigned>(::geteuid()), name);
	int fd = BindAbstract(path);
	if (fd < 0) {
		if (errno == EADDRINUSE)
			return B_NAME_IN_USE;
		return B_FROM_POSIX_ERROR(errno);
	}

	{
		std::lock_guard<std::mutex> lock(port->mu);
		if (port->deleted || port->closed
			|| port->stop.load(std::memory_order_acquire)) {
			::close(fd);
			return B_BAD_PORT_ID;
		}
		int expected = -1;
		if (!port->serviceFd.compare_exchange_strong(expected, fd,
				std::memory_order_release, std::memory_order_acquire)) {
			expected = -1;
			if (!port->serviceExtraFd.compare_exchange_strong(expected, fd,
					std::memory_order_release, std::memory_order_acquire)) {
				::close(fd);
				return B_BUSY;
			}
		}
		EpollAdd(*port, fd);
	}
	if (port->wakeFd >= 0) {
		uint64_t one = 1;
		ssize_t wrote = ::write(port->wakeFd, &one, sizeof(one));
		(void)wrote;
	}
	return B_OK;
}

// Connect to \0kanso/<uid>/service/<name>.
static status_t
ConnectService(const char* name, uid_t uid, int* out)
{
	char path[96];
	std::snprintf(path, sizeof(path), "kanso/%u/service/%s",
		static_cast<unsigned>(uid), name);
	sockaddr_un addr;
	socklen_t len = AbstractAddress(&addr, path);
	if (len == 0)
		return B_NAME_NOT_FOUND;

	int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0) {
		int err = errno;
		::close(fd);
		if (err == ECONNREFUSED || err == ENOENT || err == ECONNRESET)
			return B_NAME_NOT_FOUND;
		return B_FROM_POSIX_ERROR(err);
	}
	*out = fd;
	return B_OK;
}

extern "C" port_id
find_port(const char* name)
{
	if (name == nullptr)
		return B_BAD_VALUE;
	if (name[0] == '\0' || std::strchr(name, '/') != nullptr)
		return B_NAME_NOT_FOUND;

	uid_t owner = ::geteuid();
	int fd = -1;
	status_t found = ConnectService(name, owner, &fd);
	if (found == B_NAME_NOT_FOUND) {
		uid_t other = FallbackServiceUid();
		if (other != static_cast<uid_t>(-1) && other != owner) {
			owner = other;
			found = ConnectService(name, owner, &fd);
		}
	}
	if (found != B_OK)
		return found;
	struct timeval tv;
	tv.tv_sec = 2;
	tv.tv_usec = 0;
	::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	ServiceHello hello;
	std::memset(&hello, 0, sizeof(hello));
	ssize_t n = ::recv(fd, &hello, sizeof(hello), MSG_WAITALL);
	ucred cred;
	std::memset(&cred, 0, sizeof(cred));
	socklen_t credLen = sizeof(cred);
	int gotCred = ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &credLen);
	::close(fd);
	if (n != static_cast<ssize_t>(sizeof(hello))
		|| hello.magic != kServiceHelloMagic || hello.port <= 0
		|| gotCred != 0 || cred.uid != owner)
		return B_NAME_NOT_FOUND;

	if (cred.pid == ::getpid()) {
		std::shared_ptr<Port> local = Lookup(hello.port);
		if (local == nullptr || local->proxy || local->deleted)
			return B_NAME_NOT_FOUND;
		return hello.port;
	}

	auto proxy = std::make_shared<Port>();
	proxy->proxy = true;
	proxy->id = hello.port;
	proxy->owner = kanso::Team();
	// The kernel's pid when this process can see the server; the
	// server's own word only when it cannot (inside a jail).
	const pid_t serverTeam = cred.pid > 0 ? cred.pid : hello.team;
	if (serverTeam <= 0)
		return B_NAME_NOT_FOUND;
	proxy->reportedTeam = serverTeam;
	CopyName(proxy->name, name);
	if (!Reg().ports.AddWithId(hello.port, proxy)) {
		std::shared_ptr<Port> existing = Lookup(hello.port);
		if (existing != nullptr && existing->proxy
			&& existing->reportedTeam == serverTeam && !existing->deleted)
			return hello.port;
		return B_NAME_NOT_FOUND;
	}
	return hello.port;
}

namespace BPrivate {

port_id
get_launch_daemon_port()
{
	// Same rule as libroot launch.cpp: the launch_daemon must not wait on
	// its own port. team_id is the pid, so compare with getpid().
	static std::mutex mutex;
	static port_id cached = -1;
	std::lock_guard<std::mutex> lock(mutex);
	if (cached >= 0)
		return cached;

	port_id id = ::find_port("system:launch_daemon");
	port_info info;
	if (_get_port_info(id, &info, sizeof(info)) == B_OK && info.team == kanso::Team())
		return -1;
	if (id >= 0)
		cached = id;
	return id;
}

}  // namespace BPrivate
