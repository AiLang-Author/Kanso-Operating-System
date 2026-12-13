// Threads and teams. thread_id is the kernel TID (gettid). Threads are
// pthread_create'd, detached, and created suspended on a futex gate.
// Records live in an IdTable keyed by TID. Exited records stay until a
// wait_for_thread collects the status, capped so fire-and-forget threads
// cannot grow without bound (Kanso keeps them until the team dies).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "core/IdTable.h"
#include "thread/team.h"
#include "thread/Futex.h"
#include "thread/jail_client.h"
#include "thread/sandbox_jail.h"

#include <OS.h>
#include <image.h>

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <sys/syscall.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <vector>

namespace thread_detail {

constexpr size_t kMaxMail = 65536;
constexpr size_t kMaxZombies = 64;
constexpr int32 kMinPriority = B_LOWEST_ACTIVE_PRIORITY;
constexpr int32 kMaxPriority = B_REAL_TIME_PRIORITY;

struct ThreadRecord {
	std::mutex mu;
	std::mutex blockMu;
	std::mutex mailMu;
	thread_id id = -1;
	pthread_t pthread{};
	bool havePthread = false;
	std::string name;
	int32 priority = B_NORMAL_PRIORITY;
	team_id team = 0;
	std::atomic<int32_t> runGate{0};
	std::atomic<int32_t> registered{0};
	std::atomic<int32_t> exitWord{0};
	std::atomic<int32_t> exitStatus{0};
	std::atomic<int> waiters{0};
	std::atomic<uint64_t> exitSeq{0};
	std::atomic<bool> exited{false};
	std::atomic<bool> killed{false};
	std::atomic<bool> receiving{false};
	bool finished = false;
	std::atomic<int32_t>* blocking = nullptr;

	bool mailFull = false;
	bool mailClosed = false;
	int32 mailCode = 0;
	thread_id mailSender = -1;
	std::vector<uint8_t> mailData;
	std::atomic<int32_t> slotFree{1};
	std::atomic<int32_t> dataReady{0};
};

// A team started by load_image(). Linux leaves an exited child as a zombie
// until its parent waits; Kanso drops a team nobody waits for. After resume,
// the image reaper (WatchImage) collects the child when it exits.
// CollectImage is the one place that reads the exec status and calls
// waitid, for the reaper, wait_for_thread and kill_thread alike. The result
// stays in the table (bounded, kKeepCollected) so a later wait_for_thread
// still gets the exit status, as Kanso's death entries allow.
struct LoadedImage {
	pid_t pid = -1;
	int resumeWrite = -1;
	int statusRead = -1;
	int pidfd = -1;
	std::atomic<int> resumed{0};

	std::mutex mu;
	std::condition_variable cv;
	bool collecting = false;
	bool collected = false;
	bool haveExecError = false;
	int execError = 0;
	siginfo_t info{};

	~LoadedImage()
	{
		CloseDescriptors();
	}

	void CloseDescriptors()
	{
		for (int* fd : {&resumeWrite, &statusRead, &pidfd}) {
			if (*fd >= 0)
				close(*fd);
			*fd = -1;
		}
	}
};

// Defined with ProcessLifetime, below. These are not function-local
// statics: exit() would destroy those while another thread is still in
// SetKernelName.
kanso::IdTable<ThreadRecord>& Threads();
kanso::IdTable<LoadedImage>& Images();
std::mutex& TrimMu();
std::mutex& CollectedMu();
std::deque<std::shared_ptr<LoadedImage>>& Collected();

std::atomic<uint64_t> gExitSeq{0};

void FinishThread(ThreadRecord* rec, status_t status);

pthread_key_t
ThreadKey()
{
	static pthread_key_t key;
	static std::once_flag once;
	std::call_once(once, [] {
		pthread_key_create(&key, [](void* p) {
			auto* rec = static_cast<ThreadRecord*>(p);
			if (rec == nullptr || rec->exited.load(std::memory_order_acquire))
				return;
			// Adopted threads (main, glibc) exit without exit_thread.
			auto held = Threads().Lookup(rec->id);
			if (held)
				FinishThread(held.get(), 0);
		});
	});
	return key;
}

int32
ClampPriority(int32 priority)
{
	if (priority < kMinPriority)
		return kMinPriority;
	if (priority > kMaxPriority)
		return kMaxPriority;
	return priority;
}

int
KansoToNice(int32 priority)
{
	if (priority < 0)
		priority = 0;
	if (priority > 99)
		priority = 99;
	if (priority <= B_NORMAL_PRIORITY) {
		if (B_NORMAL_PRIORITY == 0)
			return 19;
		return (B_NORMAL_PRIORITY - priority) * 19 / B_NORMAL_PRIORITY;
	}
	return -((priority - B_NORMAL_PRIORITY) * 20) / (99 - B_NORMAL_PRIORITY);
}

void
ApplyScheduling(pid_t tid, int32 priority)
{
	if (priority >= B_FIRST_REAL_TIME_PRIORITY) {
		sched_param param{};
		int minPriority = sched_get_priority_min(SCHED_FIFO);
		int maxPriority = sched_get_priority_max(SCHED_FIFO);
		int rt = minPriority + (priority - B_FIRST_REAL_TIME_PRIORITY);
		if (rt < minPriority)
			rt = minPriority;
		if (rt > maxPriority)
			rt = maxPriority;
		param.sched_priority = rt;
		// EPERM: no permission to raise. Caller still records the request.
		sched_setscheduler(tid, SCHED_FIFO, &param);
		return;
	}

	sched_param param{};
	param.sched_priority = 0;
	sched_setscheduler(tid, SCHED_OTHER, &param);
	setpriority(PRIO_PROCESS, tid, KansoToNice(priority));
}

void
SetKernelName(pid_t tid, const std::string& name)
{
	std::string path = "/proc/self/task/" + std::to_string(tid) + "/comm";
	int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	char shortName[16];
	if (name.empty())
		snprintf(shortName, sizeof(shortName), "thread");
	else
		snprintf(shortName, sizeof(shortName), "%s", name.c_str());
	ssize_t wrote = write(fd, shortName, strlen(shortName));
	(void)wrote;
	close(fd);
}

bool
ReadFile(const std::string& path, std::string* out)
{
	FILE* file = fopen(path.c_str(), "re");
	if (file == nullptr)
		return false;
	out->clear();
	char buf[4096];
	size_t n = 0;
	while ((n = fread(buf, 1, sizeof(buf), file)) > 0)
		out->append(buf, n);
	fclose(file);
	return true;
}

std::string
CommOf(const std::string& stat)
{
	auto open = stat.find('(');
	auto close = stat.rfind(')');
	if (open == std::string::npos || close == std::string::npos || close <= open)
		return {};
	return stat.substr(open + 1, close - open - 1);
}

bool
StatNumbers(const std::string& stat, std::vector<long long>* nums,
	std::string* state)
{
	auto close = stat.rfind(')');
	if (close == std::string::npos)
		return false;
	std::istringstream in(stat.substr(close + 1));
	in >> *state;
	nums->clear();
	// Signed: real-time priority and a negative nice are in this list.
	// An unsigned extract stops at the minus and drops starttime.
	long long value = 0;
	while (nums->size() < 22 && (in >> value))
		nums->push_back(value);
	return !state->empty() && nums->size() >= 19;
}

bigtime_t
TicksToMicros(unsigned long long ticks)
{
	long hz = sysconf(_SC_CLK_TCK);
	if (hz <= 0)
		hz = 100;
	return static_cast<bigtime_t>(ticks * 1000000ULL / static_cast<unsigned long long>(hz));
}

bigtime_t
NonNegTicks(long long ticks)
{
	if (ticks <= 0)
		return 0;
	return TicksToMicros(static_cast<unsigned long long>(ticks));
}

void
TrimZombies()
{
	std::lock_guard<std::mutex> trimLock(TrimMu());
	struct Item {
		uint64_t seq;
		thread_id id;
	};
	std::vector<Item> zombies;
	int32 cookie = 0;
	while (auto rec = Threads().NextAfter(&cookie)) {
		if (rec->exitSeq.load(std::memory_order_acquire) == 0)
			continue;
		std::lock_guard<std::mutex> lock(rec->mu);
		if (rec->finished && rec->waiters.load(std::memory_order_acquire) == 0
			&& rec->exitSeq.load(std::memory_order_acquire) != 0) {
			zombies.push_back({rec->exitSeq.load(std::memory_order_relaxed),
				rec->id});
		}
	}
	if (zombies.size() <= kMaxZombies)
		return;
	std::sort(zombies.begin(), zombies.end(),
		[](const Item& a, const Item& b) { return a.seq < b.seq; });
	size_t extra = zombies.size() - kMaxZombies;
	for (size_t i = 0; i < extra; i++) {
		auto rec = Threads().Lookup(zombies[i].id);
		if (!rec)
			continue;
		bool drop = false;
		{
			std::lock_guard<std::mutex> lock(rec->mu);
			drop = rec->finished && rec->waiters.load() == 0
				&& rec->exitSeq.load() == zombies[i].seq;
		}
		if (drop)
			Threads().Remove(zombies[i].id);
	}
}

void
CloseMailbox(ThreadRecord* rec)
{
	{
		std::lock_guard<std::mutex> lock(rec->mailMu);
		rec->mailClosed = true;
		rec->slotFree.store(1, std::memory_order_release);
		rec->dataReady.store(1, std::memory_order_release);
	}
	kanso::FutexWake(&rec->slotFree, INT32_MAX);
	kanso::FutexWake(&rec->dataReady, INT32_MAX);
}

struct ExitCallback {
	void (*function)(void*);
	void* argument;
	ExitCallback* next;
};

thread_local ExitCallback* gOnExit = nullptr;

void
RunOnExitCallbacks()
{
	while (gOnExit != nullptr) {
		ExitCallback* node = gOnExit;
		gOnExit = node->next;
		void (*function)(void*) = node->function;
		void* argument = node->argument;
		delete node;
		function(argument);
	}
}

void
FinishThread(ThreadRecord* rec, status_t status)
{
	bool runCallbacks = false;
	{
		std::lock_guard<std::mutex> lock(rec->mu);
		// Callbacks belong to the thread that registered them.
		if (!rec->finished && rec->id == gettid())
			runCallbacks = true;
	}
	if (runCallbacks)
		RunOnExitCallbacks();

	bool won = false;
	{
		std::lock_guard<std::mutex> lock(rec->mu);
		if (!rec->finished) {
			rec->finished = true;
			rec->exitStatus.store(status, std::memory_order_relaxed);
			rec->exitSeq.store(gExitSeq.fetch_add(1) + 1, std::memory_order_relaxed);
			rec->exited.store(true, std::memory_order_release);
			rec->exitWord.store(1, std::memory_order_release);
			won = true;
		}
	}
	if (!won)
		return;
	kanso::FutexWake(&rec->exitWord, INT32_MAX);
	CloseMailbox(rec);
	if (rec->waiters.load(std::memory_order_acquire) == 0)
		TrimZombies();
}

void
ThreadCleanup(void* arg)
{
	auto* rec = static_cast<ThreadRecord*>(arg);
	if (rec != nullptr && !rec->exited.load(std::memory_order_acquire))
		FinishThread(rec, B_INTERRUPTED);
}

std::shared_ptr<ThreadRecord>
AdoptTid(pid_t tid, bool current)
{
	if (tid <= 0)
		return nullptr;
	if (auto existing = Threads().Lookup(tid))
		return existing;

	std::string stat;
	std::string path = "/proc/self/task/" + std::to_string(tid) + "/stat";
	if (!ReadFile(path, &stat))
		return nullptr;

	auto rec = std::make_shared<ThreadRecord>();
	rec->id = tid;
	rec->team = kanso::Team();
	rec->priority = B_NORMAL_PRIORITY;
	rec->runGate.store(1, std::memory_order_relaxed);
	rec->name = CommOf(stat);
	if (current) {
		rec->pthread = pthread_self();
		rec->havePthread = true;
	}
	if (!Threads().AddWithId(tid, rec))
		return Threads().Lookup(tid);
	if (current)
		pthread_setspecific(ThreadKey(), rec.get());
	return rec;
}

std::shared_ptr<ThreadRecord>
CurrentRecord()
{
	auto* raw = static_cast<ThreadRecord*>(pthread_getspecific(ThreadKey()));
	if (raw != nullptr) {
		if (auto held = Threads().Lookup(raw->id))
			return held;
	}
	return AdoptTid(gettid(), true);
}

// Kanso's <dirent.h> is on the include path and does not match glibc's
// readdir() layout, so /proc scans use the Linux getdents64 record directly.
struct LinuxDirent64 {
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[256];
};

static_assert(offsetof(LinuxDirent64, name) == 19, "linux_dirent64 name");

template<typename Fn>
status_t
ForEachDirName(const char* path, Fn&& fn)
{
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	alignas(LinuxDirent64) char buf[8192];
	for (;;) {
		long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
		if (n < 0) {
			int err = errno;
			close(fd);
			return B_FROM_POSIX_ERROR(err);
		}
		if (n == 0)
			break;
		for (long pos = 0; pos < n;) {
			auto* ent = reinterpret_cast<LinuxDirent64*>(buf + pos);
			if (ent->reclen == 0)
				break;
			fn(ent->name);
			pos += ent->reclen;
		}
	}
	close(fd);
	return B_OK;
}

void
AdoptAllTasks()
{
	ForEachDirName("/proc/self/task", [](const char* name) {
		if (name[0] < '0' || name[0] > '9')
			return;
		pid_t tid = static_cast<pid_t>(atoi(name));
		AdoptTid(tid, tid == gettid());
	});
}

thread_state
MapState(const ThreadRecord& rec, const std::string& procState)
{
	if (rec.receiving.load(std::memory_order_acquire))
		return B_THREAD_RECEIVING;
	if (!rec.exited.load(std::memory_order_acquire)
		&& rec.runGate.load(std::memory_order_acquire) == 0) {
		return B_THREAD_SUSPENDED;
	}
	if (procState.empty())
		return B_THREAD_RUNNING;
	switch (procState[0]) {
		case 'R':
			return B_THREAD_RUNNING;
		case 'D':
			return B_THREAD_WAITING;
		case 'T':
		case 't':
			return B_THREAD_SUSPENDED;
		case 'S':
		default:
			return B_THREAD_WAITING;
	}
}

void
FillThreadInfo(const ThreadRecord& rec, thread_info* info)
{
	memset(info, 0, sizeof(*info));
	info->thread = rec.id;
	info->team = rec.team != 0 ? rec.team : kanso::Team();
	snprintf(info->name, sizeof(info->name), "%s", rec.name.c_str());
	info->priority = rec.priority;
	info->sem = -1;
	info->state = B_THREAD_RUNNING;

	std::string stat;
	std::string state;
	std::vector<long long> nums;
	if (ReadFile("/proc/self/task/" + std::to_string(rec.id) + "/stat", &stat)
		&& StatNumbers(stat, &nums, &state) && nums.size() >= 12) {
		info->user_time = NonNegTicks(nums[10]);
		info->kernel_time = NonNegTicks(nums[11]);
		info->state = MapState(rec, state);
	} else {
		info->state = MapState(rec, {});
	}

	std::string maps;
	if (ReadFile("/proc/self/task/" + std::to_string(rec.id) + "/maps", &maps)) {
		std::istringstream lines(maps);
		std::string line;
		while (std::getline(lines, line)) {
			if (line.find("[stack]") == std::string::npos)
				continue;
			unsigned long start = 0;
			unsigned long end = 0;
			if (sscanf(line.c_str(), "%lx-%lx", &start, &end) == 2) {
				info->stack_base = reinterpret_cast<void*>(start);
				info->stack_end = reinterpret_cast<void*>(end);
			}
			break;
		}
	}
}

struct SpawnArg {
	thread_func func;
	void* data;
	std::shared_ptr<ThreadRecord> rec;
};

void*
Trampoline(void* arg)
{
	std::unique_ptr<SpawnArg> spawn(static_cast<SpawnArg*>(arg));
	std::shared_ptr<ThreadRecord> rec = spawn->rec;
	thread_func func = spawn->func;
	void* data = spawn->data;
	spawn.reset();

	pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, nullptr);
	pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, nullptr);

	rec->id = gettid();
	rec->pthread = pthread_self();
	rec->havePthread = true;
	rec->team = kanso::Team();
	if (!Threads().AddWithId(rec->id, rec)) {
		FinishThread(rec.get(), B_NO_MORE_THREADS);
		rec->registered.store(2, std::memory_order_release);
		kanso::FutexWake(&rec->registered, 1);
		return nullptr;
	}
	pthread_setspecific(ThreadKey(), rec.get());
	SetKernelName(rec->id, rec->name);
	ApplyScheduling(rec->id, rec->priority);

	pthread_cleanup_push(ThreadCleanup, rec.get());

	rec->registered.store(1, std::memory_order_release);
	kanso::FutexWake(&rec->registered, 1);

	while (rec->runGate.load(std::memory_order_acquire) == 0
		&& !rec->killed.load(std::memory_order_acquire)) {
		kanso::FutexWaitForever(&rec->runGate, 0);
	}

	status_t status = B_INTERRUPTED;
	if (!rec->killed.load(std::memory_order_acquire))
		status = func != nullptr ? func(data) : B_OK;

	int oldState = 0;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &oldState);
	FinishThread(rec.get(), status);
	pthread_setcancelstate(oldState, nullptr);
	pthread_cleanup_pop(0);
	pthread_exit(nullptr);
	return nullptr;
}

// Collected images kept for a late wait_for_thread. Oldest go first.
constexpr size_t kKeepCollected = 256;

void
NoteCollected(const std::shared_ptr<LoadedImage>& image)
{
	std::lock_guard<std::mutex> lock(CollectedMu());
	auto& collected = Collected();
	collected.push_back(image);
	while (collected.size() > kKeepCollected) {
		const std::shared_ptr<LoadedImage>& old = collected.front();
		Images().RemoveIf(old->pid, old.get());
		collected.pop_front();
	}
}

void UnwatchImage(const std::shared_ptr<LoadedImage>& image);

// Reads the exec status and reaps the child. block=false only after the
// pidfd reported the exit (the reaper). Returns B_OK once the image is
// collected (by this call or an earlier one), B_WOULD_BLOCK if another
// caller is collecting it or it has not exited, else the error.
status_t
CollectImage(const std::shared_ptr<LoadedImage>& image, bool block)
{
	std::unique_lock<std::mutex> lock(image->mu);
	while (!image->collected && image->collecting) {
		if (!block)
			return B_WOULD_BLOCK;
		image->cv.wait(lock);
	}
	if (image->collected)
		return B_OK;
	image->collecting = true;
	lock.unlock();

	// The child writes errno here if exec fails. A successful exec closes
	// the pipe (O_CLOEXEC), so after the exit this read returns at once.
	int err = 0;
	size_t got = 0;
	status_t error = B_OK;
	while (got < sizeof(err)) {
		ssize_t n = read(image->statusRead, reinterpret_cast<char*>(&err) + got,
			sizeof(err) - got);
		if (n == 0)
			break;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			error = B_FROM_POSIX_ERROR(errno);
			break;
		}
		got += static_cast<size_t>(n);
	}

	siginfo_t info{};
	bool reaped = false;
	if (error == B_OK) {
		int flags = WEXITED | (block ? 0 : WNOHANG);
		int rc;
		while ((rc = waitid(P_PIDFD, static_cast<id_t>(image->pidfd), &info,
				flags)) < 0 && errno == EINTR) {
		}
		if (rc == 0 && info.si_pid != 0)
			reaped = true;
		else if (rc == 0)
			error = B_WOULD_BLOCK;
		else if (errno == ECHILD) {
			// Reaped outside libkanso (waitpid(-1), SIGCHLD ignored).
			reaped = true;
			info = siginfo_t{};
			info.si_code = CLD_KILLED;
		} else
			error = B_FROM_POSIX_ERROR(errno);
	}

	if (reaped)
		UnwatchImage(image);

	lock.lock();
	image->collecting = false;
	if (reaped) {
		image->collected = true;
		image->info = info;
		image->haveExecError = got == sizeof(err);
		image->execError = err;
		// The kept record needs only the status, not the descriptors.
		image->CloseDescriptors();
	}
	image->cv.notify_all();
	lock.unlock();

	if (!reaped)
		return error;
	NoteCollected(image);
	return B_OK;
}

// One thread per process watches the pidfds of resumed images and collects
// each child when it exits.
struct ImageReaper {
	std::mutex mu;
	int epfd = -1;
	std::map<pid_t, std::shared_ptr<LoadedImage>> watched;
};

// exit() runs static destructors on one thread while another thread can
// still be in the spawn trampoline or rename_thread, both of which call
// SetKernelName. That builds "/proc/self/task/" + tid + "/comm". Destroying
// the table under it (a record's mutex, or the std::string it is naming)
// corrupts the heap, and the next append stores through a non-canonical
// pointer: general protection fault, error 0.
//
// fork() copies the tables, including mutexes locked by threads that do
// not exist in the child. The child installs empty tables and does not
// delete the inherited ones: destroying a locked mutex is undefined. The
// duplicated epoll fd is closed so the child does not see the parent's
// image exits. The watched map is left alone; fork can catch it mid-update.
struct ProcessLifetime {
	kanso::IdTable<ThreadRecord> threads;
	kanso::IdTable<LoadedImage> images;
	std::mutex trimMu;
	std::mutex collectedMu;
	std::deque<std::shared_ptr<LoadedImage>> collected;
	ImageReaper reaper;
};

namespace {

std::atomic<ProcessLifetime*> gLifetime{nullptr};

void
AbandonLifetimeInChild()
{
	// Single-threaded: the other threads did not survive fork.
	ProcessLifetime* inherited = gLifetime.load(std::memory_order_relaxed);
	gLifetime.store(new ProcessLifetime(), std::memory_order_release);
	if (inherited != nullptr && inherited->reaper.epfd >= 0) {
		close(inherited->reaper.epfd);
		inherited->reaper.epfd = -1;
	}
	// The forking thread's key still points at a record in the abandoned
	// table. Drop it without running the key destructor, which would lock
	// that record. The next lookup adopts this thread into the new table.
	pthread_setspecific(ThreadKey(), nullptr);
}

void
InitLifetime()
{
	// glibc registers its malloc handler first. Child handlers run in
	// registration order, so this one may allocate.
	pthread_atfork(nullptr, nullptr, AbandonLifetimeInChild);
	gLifetime.store(new ProcessLifetime(), std::memory_order_release);
}

void
EnsureLifetime()
{
	if (gLifetime.load(std::memory_order_acquire) != nullptr)
		return;
	// Unlocked once published. exit() does not destroy it, and the child
	// replaces the pointer before any later call.
	static std::mutex initMu;
	std::lock_guard<std::mutex> lock(initMu);
	if (gLifetime.load(std::memory_order_relaxed) == nullptr)
		InitLifetime();
}

struct LifetimeEarly {
	LifetimeEarly() { EnsureLifetime(); }
} gLifetimeEarly;

}  // namespace

ProcessLifetime&
Lifetime()
{
	EnsureLifetime();
	return *gLifetime.load(std::memory_order_acquire);
}

kanso::IdTable<ThreadRecord>&
Threads()
{
	return Lifetime().threads;
}

kanso::IdTable<LoadedImage>&
Images()
{
	return Lifetime().images;
}

std::mutex&
TrimMu()
{
	return Lifetime().trimMu;
}

std::mutex&
CollectedMu()
{
	return Lifetime().collectedMu;
}

std::deque<std::shared_ptr<LoadedImage>>&
Collected()
{
	return Lifetime().collected;
}

ImageReaper&
Reaper()
{
	return Lifetime().reaper;
}

void*
ReaperLoop(void*)
{
	sigset_t all;
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, nullptr);
	prctl(PR_SET_NAME, "image reaper", 0, 0, 0);

	ImageReaper& reaper = Reaper();
	epoll_event events[16];
	for (;;) {
		int n = epoll_wait(reaper.epfd, events, 16, -1);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return nullptr;
		}
		for (int i = 0; i < n; i++) {
			pid_t pid = static_cast<pid_t>(events[i].data.u64);
			std::shared_ptr<LoadedImage> image;
			{
				std::lock_guard<std::mutex> lock(reaper.mu);
				auto it = reaper.watched.find(pid);
				if (it == reaper.watched.end())
					continue;
				image = std::move(it->second);
				reaper.watched.erase(it);
				epoll_ctl(reaper.epfd, EPOLL_CTL_DEL, image->pidfd, nullptr);
			}
			// A wait_for_thread already collecting it finishes the job.
			CollectImage(image, false);
		}
	}
}

void
WatchImage(const std::shared_ptr<LoadedImage>& image)
{
	ImageReaper& reaper = Reaper();
	std::lock_guard<std::mutex> lock(reaper.mu);
	if (reaper.epfd < 0) {
		int epfd = epoll_create1(EPOLL_CLOEXEC);
		if (epfd < 0)
			return;
		pthread_t thread;
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		reaper.epfd = epfd;
		if (pthread_create(&thread, &attr, ReaperLoop, nullptr) != 0) {
			close(epfd);
			reaper.epfd = -1;
			pthread_attr_destroy(&attr);
			return;
		}
		pthread_attr_destroy(&attr);
	}
	epoll_event event{};
	event.events = EPOLLIN;
	event.data.u64 = static_cast<uint64_t>(image->pid);
	if (epoll_ctl(reaper.epfd, EPOLL_CTL_ADD, image->pidfd, &event) == 0)
		reaper.watched[image->pid] = image;
}

// Called by the collector before it closes the pidfd. The reaper already
// dropped the image if the exit came through it.
void
UnwatchImage(const std::shared_ptr<LoadedImage>& image)
{
	ImageReaper& reaper = Reaper();
	std::lock_guard<std::mutex> lock(reaper.mu);
	auto it = reaper.watched.find(image->pid);
	if (it == reaper.watched.end() || it->second != image)
		return;
	epoll_ctl(reaper.epfd, EPOLL_CTL_DEL, image->pidfd, nullptr);
	reaper.watched.erase(it);
}

status_t
ResumeImage(const std::shared_ptr<LoadedImage>& image)
{
	int expected = 0;
	if (!image->resumed.compare_exchange_strong(expected, 1))
		return B_BAD_THREAD_STATE;
	char byte = 1;
	while (write(image->resumeWrite, &byte, 1) < 0) {
		if (errno == EINTR)
			continue;
		return B_FROM_POSIX_ERROR(errno);
	}
	WatchImage(image);
	return B_OK;
}

status_t
WaitImage(const std::shared_ptr<LoadedImage>& image, status_t* out)
{
	if (image->resumed.load(std::memory_order_acquire) == 0) {
		status_t resume = ResumeImage(image);
		if (resume != B_OK && resume != B_BAD_THREAD_STATE)
			return resume;
	}

	status_t error = CollectImage(image, true);
	if (error != B_OK)
		return error;
	Images().RemoveIf(image->pid, image.get());

	if (image->haveExecError)
		return B_FROM_POSIX_ERROR(image->execError);
	if (out != nullptr) {
		if (image->info.si_code == CLD_EXITED)
			*out = image->info.si_status;
		else
			*out = B_INTERRUPTED;
	}
	return B_OK;
}

// PF_KTHREAD from include/linux/sched.h. Field 9 of /proc/<pid>/stat
// (flags). StatNumbers stores that field at index 5, after it has
// consumed the state character.
constexpr unsigned long long kPfKthread = 0x00200000ULL;
constexpr size_t kStatFlags = 5;
constexpr size_t kStatUtime = 10;
constexpr size_t kStatStime = 11;
constexpr size_t kStatCutime = 12;
constexpr size_t kStatCstime = 13;
constexpr size_t kStatPriority = 14;
constexpr size_t kStatNice = 15;
constexpr size_t kStatStart = 18;

bool
TeamExists(team_id team)
{
	std::string path = "/proc/" + std::to_string(team);
	return access(path.c_str(), F_OK) == 0;
}

bool
ReadStatNums(pid_t pid, std::string* stat, std::vector<long long>* nums,
	std::string* state)
{
	if (!ReadFile("/proc/" + std::to_string(pid) + "/stat", stat))
		return false;
	return StatNumbers(*stat, nums, state);
}

bool
KernelFlags(long long flags)
{
	return (static_cast<unsigned long long>(flags) & kPfKthread) != 0;
}

// A kernel thread, including kthreadd itself. pid 2 is the kernel team
// even when its stat cannot be read, so a failed read still refuses it.
bool
TaskIsKernel(pid_t pid)
{
	if (pid <= 0)
		return false;
	std::string stat;
	std::vector<long long> nums;
	std::string state;
	if (!ReadStatNums(pid, &stat, &nums, &state) || nums.size() <= kStatFlags)
		return pid == B_SYSTEM_TEAM;
	return KernelFlags(nums[kStatFlags]) || pid == B_SYSTEM_TEAM;
}

// User: flags were read and PF_KTHREAD is clear. Kernel: pid 2, the flag,
// or a live task whose flags could not be read (do not signal it).
// Missing: no /proc entry.
enum class TaskKind {
	User,
	Kernel,
	Missing
};

TaskKind
ClassifyTask(pid_t pid)
{
	if (pid <= 0)
		return TaskKind::Missing;
	if (pid == B_SYSTEM_TEAM)
		return TaskKind::Kernel;
	std::string stat;
	std::vector<long long> nums;
	std::string state;
	if (!ReadStatNums(pid, &stat, &nums, &state) || nums.size() <= kStatFlags) {
		if (!TeamExists(pid))
			return TaskKind::Missing;
		return TaskKind::Kernel;
	}
	if (KernelFlags(nums[kStatFlags]))
		return TaskKind::Kernel;
	return TaskKind::User;
}

void
TrimTrailingNewline(std::string* text)
{
	while (!text->empty()
		&& (text->back() == '\n' || text->back() == '\r')) {
		text->pop_back();
	}
}

bool
ReadComm(pid_t pid, std::string* comm)
{
	if (!ReadFile("/proc/" + std::to_string(pid) + "/comm", comm))
		return false;
	TrimTrailingNewline(comm);
	return !comm->empty();
}

template<typename Fn>
status_t
ForEachProcPid(Fn&& fn)
{
	return ForEachDirName("/proc", [&](const char* name) {
		if (name[0] < '0' || name[0] > '9')
			return;
		char* end = nullptr;
		long pid = strtol(name, &end, 10);
		if (end == name || *end != '\0' || pid <= 0 || pid > INT32_MAX)
			return;
		fn(static_cast<pid_t>(pid));
	});
}

template<typename Pred>
status_t
NextProcPid(int32 floor, Pred pred, pid_t* out)
{
	pid_t next = INT32_MAX;
	bool found = false;
	status_t scan = ForEachProcPid([&](pid_t pid) {
		if (pid <= floor || pid >= next)
			return;
		if (!pred(pid))
			return;
		next = pid;
		found = true;
	});
	if (scan != B_OK)
		return scan;
	if (!found)
		return B_BAD_VALUE;
	*out = next;
	return B_OK;
}

int32
PriorityFromStat(long long statPriority, long long nice)
{
	// task_prio is negative for SCHED_FIFO/RR: -1 minus the rt priority.
	if (statPriority < 0) {
		int rt = static_cast<int>(-statPriority - 1);
		if (rt < 1)
			rt = 1;
		if (rt > 99)
			rt = 99;
		int32 priority = B_FIRST_REAL_TIME_PRIORITY
			+ (rt - 1) * (B_REAL_TIME_PRIORITY - B_FIRST_REAL_TIME_PRIORITY) / 98;
		return ClampPriority(priority);
	}
	if (nice <= 0) {
		int32 priority = B_NORMAL_PRIORITY
			+ static_cast<int32>((-nice) * (99 - B_NORMAL_PRIORITY) / 20);
		return ClampPriority(priority);
	}
	int32 priority = B_NORMAL_PRIORITY
		- static_cast<int32>(nice * B_NORMAL_PRIORITY / 19);
	if (priority < B_IDLE_PRIORITY)
		priority = B_IDLE_PRIORITY;
	return priority;
}

thread_state
MapProcState(const std::string& procState)
{
	if (procState.empty())
		return B_THREAD_RUNNING;
	switch (procState[0]) {
		case 'R':
			return B_THREAD_RUNNING;
		case 'D':
			return B_THREAD_WAITING;
		case 'T':
		case 't':
			return B_THREAD_SUSPENDED;
		case 'Z':
		case 'I':
			return B_THREAD_ASLEEP;
		case 'S':
		default:
			return B_THREAD_WAITING;
	}
}

void
FillStack(pid_t tid, thread_info* info)
{
	std::string maps;
	if (!ReadFile("/proc/" + std::to_string(tid) + "/maps", &maps))
		return;
	std::istringstream lines(maps);
	std::string line;
	while (std::getline(lines, line)) {
		if (line.find("[stack]") == std::string::npos)
			continue;
		unsigned long start = 0;
		unsigned long end = 0;
		if (sscanf(line.c_str(), "%lx-%lx", &start, &end) == 2) {
			info->stack_base = reinterpret_cast<void*>(start);
			info->stack_end = reinterpret_cast<void*>(end);
		}
		break;
	}
}

status_t
FillProcThread(pid_t tid, thread_info* info)
{
	std::string stat;
	std::vector<long long> nums;
	std::string state;
	if (!ReadStatNums(tid, &stat, &nums, &state) || nums.size() <= kStatFlags)
		return B_BAD_THREAD_ID;

	const bool kernel = KernelFlags(nums[kStatFlags]) || tid == B_SYSTEM_TEAM;
	team_id team = B_SYSTEM_TEAM;
	if (!kernel) {
		std::string status;
		if (!ReadFile("/proc/" + std::to_string(tid) + "/status", &status))
			return B_BAD_THREAD_ID;
		auto field = status.find("Tgid:");
		if (field == std::string::npos)
			return B_BAD_THREAD_ID;
		team = atoi(status.c_str() + field + strlen("Tgid:"));
		if (team <= 0)
			return B_BAD_THREAD_ID;
	}

	memset(info, 0, sizeof(*info));
	info->thread = tid;
	info->team = team;
	info->sem = -1;
	info->priority = B_NORMAL_PRIORITY;
	info->state = MapProcState(state);
	std::string comm;
	if (ReadComm(tid, &comm))
		snprintf(info->name, sizeof(info->name), "%s", comm.c_str());
	else
		snprintf(info->name, sizeof(info->name), "%s", CommOf(stat).c_str());
	if (info->name[0] == '\0')
		snprintf(info->name, sizeof(info->name), "thread");
	if (nums.size() > kStatStime) {
		info->user_time = NonNegTicks(nums[kStatUtime]);
		info->kernel_time = NonNegTicks(nums[kStatStime]);
	}
	if (nums.size() > kStatNice)
		info->priority = PriorityFromStat(nums[kStatPriority], nums[kStatNice]);
	FillStack(tid, info);
	return B_OK;
}

status_t
KernelTeamUsage(int32 who, team_usage_info* info)
{
	const size_t userIndex = who == B_TEAM_USAGE_CHILDREN ? kStatCutime : kStatUtime;
	const size_t kernelIndex = userIndex + 1;
	long long user = 0;
	long long kernel = 0;
	status_t scan = ForEachProcPid([&](pid_t pid) {
		std::string stat;
		std::vector<long long> nums;
		std::string state;
		if (!ReadStatNums(pid, &stat, &nums, &state))
			return;
		if (nums.size() <= kernelIndex || nums.size() <= kStatFlags)
			return;
		if (!KernelFlags(nums[kStatFlags]) && pid != B_SYSTEM_TEAM)
			return;
		if (nums[userIndex] > 0)
			user += nums[userIndex];
		if (nums[kernelIndex] > 0)
			kernel += nums[kernelIndex];
	});
	if (scan != B_OK)
		return scan;
	info->user_time = NonNegTicks(user);
	info->kernel_time = NonNegTicks(kernel);
	return B_OK;
}

status_t
FillKernelTeam(team_info* info)
{
	if (!TeamExists(B_SYSTEM_TEAM))
		return B_BAD_TEAM_ID;
	std::string stat;
	std::vector<long long> nums;
	std::string state;
	if (!ReadStatNums(B_SYSTEM_TEAM, &stat, &nums, &state)
		|| nums.size() <= kStatStart) {
		return B_BAD_TEAM_ID;
	}

	int32 threads = 0;
	status_t scan = ForEachProcPid([&](pid_t pid) {
		std::string one;
		std::vector<long long> n;
		std::string st;
		if (!ReadStatNums(pid, &one, &n, &st) || n.size() <= kStatFlags)
			return;
		if (KernelFlags(n[kStatFlags]) || pid == B_SYSTEM_TEAM)
			threads++;
	});
	if (scan != B_OK)
		return scan;

	memset(info, 0, sizeof(*info));
	info->team = B_SYSTEM_TEAM;
	info->thread_count = threads;
	info->debugger_nub_thread = -1;
	info->debugger_nub_port = -1;
	info->argc = 1;
	// Kanso's kernel team name. Not kthreadd: ProcessController labels
	// the row from args.
	snprintf(info->args, sizeof(info->args), "kernel_team");
	snprintf(info->name, sizeof(info->name), "kernel_team");
	info->uid = 0;
	info->gid = 0;
	info->real_uid = 0;
	info->real_gid = 0;
	// kthreadd's parent is swapper (pid 0), which is not a team.
	// Kanso reports -1 when the kernel team has no parent.
	info->parent = -1;
	info->group_id = static_cast<pid_t>(nums[1]);
	info->session_id = static_cast<pid_t>(nums[2]);
	info->start_time = NonNegTicks(nums[kStatStart]);
	// team_info has no memory field. Each kernel thread's VmRSS is 0.
	// The meaningful kernel figure is /proc/meminfo SUnreclaim +
	// KernelStack + PageTables + VmallocUsed + Percpu. It is not a sum
	// of those threads, and nothing in team_info can carry it.
	return B_OK;
}

// Smallest tid in /proc/<tgid>/task above floor. A missing task directory
// is B_BAD_TEAM_ID. No further tid is B_BAD_VALUE, the end code
// get_next_thread_info already returns.
status_t
NextTaskTid(pid_t tgid, int32 floor, pid_t* out)
{
	std::string path = "/proc/" + std::to_string(tgid) + "/task";
	pid_t next = INT32_MAX;
	bool found = false;
	status_t scan = ForEachDirName(path.c_str(), [&](const char* name) {
		if (name[0] < '0' || name[0] > '9')
			return;
		char* end = nullptr;
		long tid = strtol(name, &end, 10);
		if (end == name || *end != '\0' || tid <= floor || tid > INT32_MAX)
			return;
		if (tid < next) {
			next = static_cast<pid_t>(tid);
			found = true;
		}
	});
	if (scan != B_OK)
		return B_BAD_TEAM_ID;
	if (!found)
		return B_BAD_VALUE;
	*out = next;
	return B_OK;
}

}  // namespace thread_detail

using namespace thread_detail;

namespace kanso {

void
ArmThreadBlock(std::atomic<int32_t>* word)
{
	auto rec = CurrentRecord();
	if (!rec)
		return;
	std::lock_guard<std::mutex> lock(rec->blockMu);
	rec->blocking = word;
	if (rec->killed.load(std::memory_order_acquire)) {
		word->store(1, std::memory_order_release);
		FutexWake(word, 1);
	}
}

void
DisarmThreadBlock()
{
	auto* raw = static_cast<ThreadRecord*>(pthread_getspecific(ThreadKey()));
	if (raw == nullptr)
		return;
	std::lock_guard<std::mutex> lock(raw->blockMu);
	raw->blocking = nullptr;
}

bool
ThreadKillRequested()
{
	auto* raw = static_cast<ThreadRecord*>(pthread_getspecific(ThreadKey()));
	return raw != nullptr && raw->killed.load(std::memory_order_acquire);
}

}  // namespace kanso

thread_id
spawn_thread(thread_func func, const char* name, int32 priority, void* data)
{
	if (func == nullptr)
		return B_BAD_VALUE;

	auto rec = std::make_shared<ThreadRecord>();
	rec->name = name != nullptr ? name : "unnamed thread";
	rec->priority = ClampPriority(priority);
	rec->team = kanso::Team();
	rec->runGate.store(0, std::memory_order_relaxed);

	auto* arg = new (std::nothrow) SpawnArg{func, data, rec};
	if (arg == nullptr)
		return B_NO_MEMORY;

	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	int rc = pthread_create(&rec->pthread, &attr, Trampoline, arg);
	pthread_attr_destroy(&attr);
	if (rc != 0) {
		delete arg;
		return B_FROM_POSIX_ERROR(rc);
	}

	while (rec->registered.load(std::memory_order_acquire) == 0)
		kanso::FutexWaitForever(&rec->registered, 0);
	if (rec->registered.load(std::memory_order_acquire) != 1)
		return B_NO_MORE_THREADS;
	return rec->id;
}

status_t
kill_thread(thread_id thread)
{
	// Before pthread_cancel or pidfd_send_signal. A kernel tid is not in
	// this process's table, so a lookup would return B_BAD_THREAD_ID.
	if (ClassifyTask(thread) == TaskKind::Kernel)
		return B_NOT_ALLOWED;

	if (thread == gettid())
		exit_thread(B_INTERRUPTED);

	// load_image() returns the child pid and keeps it out of the thread
	// table until resume. A failed launch kills that id.
	if (auto image = Images().Lookup(thread)) {
		{
			// The collector closes the pidfd under this lock, so it is
			// still this child's while we hold it.
			std::lock_guard<std::mutex> lock(image->mu);
			if (image->collected) {
				Images().RemoveIf(thread, image.get());
				return B_BAD_THREAD_ID;
			}
			syscall(SYS_pidfd_send_signal, image->pidfd, SIGKILL, nullptr, 0);
		}
		CollectImage(image, true);
		Images().RemoveIf(thread, image.get());
		return B_OK;
	}

	auto rec = Threads().Lookup(thread);
	if (!rec || rec->exited.load(std::memory_order_acquire))
		return B_BAD_THREAD_ID;

	rec->killed.store(true, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(rec->blockMu);
		if (rec->blocking != nullptr) {
			rec->blocking->store(1, std::memory_order_release);
			kanso::FutexWake(rec->blocking, 1);
		}
	}
	rec->runGate.store(1, std::memory_order_release);
	kanso::FutexWake(&rec->runGate, INT32_MAX);
	CloseMailbox(rec.get());
	if (!rec->havePthread)
		return B_NOT_SUPPORTED;
	int rc = pthread_cancel(rec->pthread);
	if (rc != 0 && rc != ESRCH)
		return B_FROM_POSIX_ERROR(rc);
	return B_OK;
}

status_t
resume_thread(thread_id thread)
{
	if (auto rec = Threads().Lookup(thread)) {
		if (rec->exited.load(std::memory_order_acquire))
			return B_BAD_THREAD_ID;
		std::lock_guard<std::mutex> lock(rec->mu);
		if (rec->finished)
			return B_BAD_THREAD_ID;
		if (rec->runGate.load(std::memory_order_acquire) != 0)
			return B_BAD_THREAD_STATE;
		rec->runGate.store(1, std::memory_order_release);
		kanso::FutexWake(&rec->runGate, 1);
		return B_OK;
	}
	if (auto image = Images().Lookup(thread))
		return ResumeImage(image);
	return B_BAD_THREAD_ID;
}

status_t
suspend_thread(thread_id thread)
{
	if (thread != gettid()) {
		auto rec = Threads().Lookup(thread);
		if (!rec || rec->exited.load(std::memory_order_acquire))
			return B_BAD_THREAD_ID;
		return B_NOT_SUPPORTED;
	}

	auto rec = CurrentRecord();
	if (!rec)
		return B_BAD_THREAD_ID;
	{
		std::lock_guard<std::mutex> lock(rec->mu);
		if (rec->finished)
			return B_BAD_THREAD_STATE;
		rec->runGate.store(0, std::memory_order_release);
	}
	while (rec->runGate.load(std::memory_order_acquire) == 0
		&& !rec->killed.load(std::memory_order_acquire)) {
		kanso::FutexWaitForever(&rec->runGate, 0);
	}
	if (rec->killed.load(std::memory_order_acquire))
		exit_thread(B_INTERRUPTED);
	return B_OK;
}

status_t
rename_thread(thread_id thread, const char* newName)
{
	if (newName == nullptr)
		return B_BAD_VALUE;
	auto rec = Threads().Lookup(thread);
	if (!rec)
		rec = AdoptTid(thread, thread == gettid());
	if (!rec || rec->exited.load(std::memory_order_acquire))
		return B_BAD_THREAD_ID;
	{
		std::lock_guard<std::mutex> lock(rec->mu);
		if (rec->finished)
			return B_BAD_THREAD_ID;
		rec->name = newName;
	}
	SetKernelName(rec->id, newName);
	return B_OK;
}

status_t
set_thread_priority(thread_id thread, int32 newPriority)
{
	// AdoptTid only reads /proc/self/task. A kernel tid must not reach
	// sched_setscheduler, and B_BAD_THREAD_ID is the wrong refusal.
	if (ClassifyTask(thread) == TaskKind::Kernel)
		return B_NOT_ALLOWED;

	auto rec = Threads().Lookup(thread);
	if (!rec)
		rec = AdoptTid(thread, thread == gettid());
	if (!rec || rec->exited.load(std::memory_order_acquire))
		return B_BAD_THREAD_ID;

	newPriority = ClampPriority(newPriority);
	int32 previous = 0;
	{
		std::lock_guard<std::mutex> lock(rec->mu);
		if (rec->finished)
			return B_BAD_THREAD_ID;
		previous = rec->priority;
		rec->priority = newPriority;
	}
	// Raising priority can fail with EPERM. The requested value is already
	// stored; the thread keeps running at the old Linux scheduling level.
	ApplyScheduling(rec->id, newPriority);
	return previous;
}

void
exit_thread(status_t status)
{
	auto rec = CurrentRecord();
	if (rec)
		FinishThread(rec.get(), status);
	pthread_exit(nullptr);
}

status_t
on_exit_thread(void (*callback)(void*), void* data)
{
	if (callback == nullptr)
		return B_BAD_VALUE;
	auto* node = new (std::nothrow) thread_detail::ExitCallback;
	if (node == nullptr)
		return B_NO_MEMORY;
	node->function = callback;
	node->argument = data;
	node->next = thread_detail::gOnExit;
	thread_detail::gOnExit = node;
	return B_OK;
}

status_t
debug_thread(thread_id /*thread*/)
{
	return B_NOT_SUPPORTED;
}

status_t
wait_for_thread(thread_id thread, status_t* returnValue)
{
	if (auto image = Images().Lookup(thread))
		return WaitImage(image, returnValue);

	if (thread == gettid())
		return B_FROM_POSIX_ERROR(EDEADLK);

	auto rec = Threads().Lookup(thread);
	if (!rec)
		return B_BAD_THREAD_ID;

	// Upstream resumes a still-suspended target so the wait cannot hang on
	// the initial gate (kernel wait_for_thread_etc).
	if (!rec->exited.load(std::memory_order_acquire)
		&& rec->runGate.load(std::memory_order_acquire) == 0) {
		resume_thread(thread);
	}

	rec->waiters.fetch_add(1, std::memory_order_acq_rel);
	while (rec->exitWord.load(std::memory_order_acquire) == 0)
		kanso::FutexWaitForever(&rec->exitWord, 0);

	status_t status = rec->exitStatus.load(std::memory_order_acquire);
	if (returnValue != nullptr)
		*returnValue = status;
	if (rec->waiters.fetch_sub(1, std::memory_order_acq_rel) == 1)
		Threads().Remove(thread);
	return B_OK;
}

thread_id
find_thread(const char* name)
{
	if (name == nullptr) {
		AdoptTid(gettid(), true);
		return gettid();
	}

	AdoptAllTasks();
	int32 cookie = 0;
	while (auto rec = Threads().NextAfter(&cookie)) {
		if (rec->exited.load(std::memory_order_acquire))
			continue;
		std::lock_guard<std::mutex> lock(rec->mu);
		if (!rec->finished && rec->name == name)
			return rec->id;
	}
	return B_NAME_NOT_FOUND;
}

status_t
_get_thread_info(thread_id id, thread_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(thread_info) || id < B_OK)
		return B_BAD_VALUE;
	// A loaded image is a new team, not a thread of this one. Launch asks
	// for its team id before resume_thread() lets it exec.
	if (auto image = Images().Lookup(id)) {
		{
			std::lock_guard<std::mutex> lock(image->mu);
			if (image->collected)
				return B_BAD_THREAD_ID;
		}
		memset(info, 0, sizeof(*info));
		info->thread = id;
		info->team = image->pid;
		info->priority = B_NORMAL_PRIORITY;
		info->sem = -1;
		info->state = image->resumed.load(std::memory_order_acquire) != 0
			? B_THREAD_RUNNING : B_THREAD_SUSPENDED;
		std::string comm;
		if (ReadFile("/proc/" + std::to_string(image->pid) + "/comm", &comm)) {
			while (!comm.empty()
				&& (comm.back() == '\n' || comm.back() == '\r')) {
				comm.pop_back();
			}
			snprintf(info->name, sizeof(info->name), "%s", comm.c_str());
		} else
			snprintf(info->name, sizeof(info->name), "image");
		return B_OK;
	}
	auto rec = Threads().Lookup(id);
	if (!rec)
		rec = AdoptTid(id, id == gettid());
	if (rec) {
		if (rec->exited.load(std::memory_order_acquire))
			return B_BAD_THREAD_ID;
		FillThreadInfo(*rec, info);
		return B_OK;
	}
	// Not a thread of this process. Kernel threads report team 2.
	return FillProcThread(id, info);
}

status_t
_get_next_thread_info(team_id team, int32* cookie, thread_info* info, size_t size)
{
	if (cookie == nullptr || info == nullptr || size != sizeof(thread_info))
		return B_BAD_VALUE;
	if (team < 0)
		return B_BAD_VALUE;

	if (team == B_SYSTEM_TEAM) {
		if (!TeamExists(B_SYSTEM_TEAM))
			return B_BAD_TEAM_ID;
		for (;;) {
			pid_t next = 0;
			status_t error = NextProcPid(*cookie, TaskIsKernel, &next);
			if (error == B_BAD_VALUE)
				return B_BAD_VALUE;
			if (error != B_OK)
				return error;
			*cookie = next;
			error = FillProcThread(next, info);
			if (error == B_OK)
				return B_OK;
		}
	}

	if (team != B_CURRENT_TEAM && team != kanso::Team()) {
		if (TaskIsKernel(team) || !TeamExists(team))
			return B_BAD_TEAM_ID;
		for (;;) {
			pid_t next = 0;
			status_t error = NextTaskTid(team, *cookie, &next);
			if (error != B_OK)
				return error;
			*cookie = next;
			error = FillProcThread(next, info);
			if (error != B_OK)
				continue;
			info->team = team;
			return B_OK;
		}
	}

	AdoptAllTasks();
	int32 cursor = *cookie;
	for (;;) {
		auto rec = Threads().NextAfter(&cursor);
		if (!rec)
			return B_BAD_VALUE;
		if (rec->exited.load(std::memory_order_acquire))
			continue;
		*cookie = cursor;
		FillThreadInfo(*rec, info);
		return B_OK;
	}
}

status_t
send_data(thread_id thread, int32 code, const void* buffer, size_t bufferSize)
{
	if (bufferSize > kMaxMail)
		return B_NO_MEMORY;
	if (bufferSize > 0 && buffer == nullptr)
		return B_BAD_ADDRESS;

	auto rec = Threads().Lookup(thread);
	if (!rec)
		rec = AdoptTid(thread, thread == gettid());
	if (!rec)
		return B_BAD_THREAD_ID;

	const auto* bytes = static_cast<const uint8_t*>(buffer);
	for (;;) {
		bool filled = false;
		{
			std::unique_lock<std::mutex> lock(rec->mailMu);
			if (rec->mailClosed || rec->exited.load(std::memory_order_acquire))
				return B_BAD_THREAD_ID;
			if (!rec->mailFull) {
				rec->mailCode = code;
				rec->mailSender = gettid();
				rec->mailData.assign(bytes, bytes + bufferSize);
				rec->mailFull = true;
				rec->dataReady.store(1, std::memory_order_release);
				filled = true;
			} else {
				rec->slotFree.store(0, std::memory_order_release);
			}
		}
		if (filled) {
			kanso::FutexWake(&rec->dataReady, 1);
			return B_OK;
		}
		kanso::FutexWaitForever(&rec->slotFree, 0);
	}
}

int32
receive_data(thread_id* sender, void* buffer, size_t bufferSize)
{
	auto rec = CurrentRecord();
	if (!rec)
		return B_BAD_THREAD_ID;

	rec->receiving.store(true, std::memory_order_release);
	for (;;) {
		int32 code = 0;
		thread_id from = -1;
		bool got = false;
		{
			std::lock_guard<std::mutex> lock(rec->mailMu);
			if (rec->mailFull) {
				code = rec->mailCode;
				from = rec->mailSender;
				if (buffer != nullptr && bufferSize > 0 && !rec->mailData.empty()) {
					size_t n = rec->mailData.size();
					if (n > bufferSize)
						n = bufferSize;
					memcpy(buffer, rec->mailData.data(), n);
				}
				rec->mailData.clear();
				rec->mailFull = false;
				rec->dataReady.store(0, std::memory_order_release);
				rec->slotFree.store(1, std::memory_order_release);
				got = true;
			} else if (rec->mailClosed) {
				rec->receiving.store(false, std::memory_order_release);
				return B_BAD_THREAD_ID;
			} else {
				rec->dataReady.store(0, std::memory_order_release);
			}
		}
		if (got) {
			kanso::FutexWake(&rec->slotFree, 1);
			rec->receiving.store(false, std::memory_order_release);
			if (sender != nullptr)
				*sender = from;
			return code;
		}
		if (rec->killed.load(std::memory_order_acquire)) {
			rec->receiving.store(false, std::memory_order_release);
			exit_thread(B_INTERRUPTED);
		}
		kanso::FutexWaitForever(&rec->dataReady, 0);
	}
}

bool
has_data(thread_id thread)
{
	auto rec = Threads().Lookup(thread);
	if (!rec)
		rec = AdoptTid(thread, thread == gettid());
	if (!rec || rec->exited.load(std::memory_order_acquire))
		return false;
	std::lock_guard<std::mutex> lock(rec->mailMu);
	return rec->mailFull;
}

status_t
kill_team(team_id team)
{
	if (team <= 0)
		return B_BAD_TEAM_ID;
	// Before any pidfd. Team 2 is refused even when /proc/2 cannot be read.
	TaskKind kind = ClassifyTask(team);
	if (kind == TaskKind::Missing)
		return B_BAD_TEAM_ID;
	if (kind == TaskKind::Kernel)
		return B_NOT_ALLOWED;
	if (team == getpid() || team == kanso::Team()) {
		int fd = static_cast<int>(syscall(SYS_pidfd_open, getpid(), 0));
		if (fd >= 0) {
			syscall(SYS_pidfd_send_signal, fd, SIGKILL, nullptr, 0);
			close(fd);
		}
		raise(SIGKILL);
		_exit(128 + SIGKILL);
	}

	int fd = static_cast<int>(syscall(SYS_pidfd_open, team, 0));
	if (fd < 0) {
		if (errno == ESRCH || errno == EINVAL)
			return B_BAD_TEAM_ID;
		return B_FROM_POSIX_ERROR(errno);
	}
	// The pidfd pins the task we opened. If that pid is a kernel thread
	// now, do not signal the fd: it may be the reused pid, and a user
	// pidfd whose /proc slot is now a kthread must not be guessed at.
	if (ClassifyTask(team) == TaskKind::Kernel) {
		close(fd);
		return B_NOT_ALLOWED;
	}
	int rc = static_cast<int>(syscall(SYS_pidfd_send_signal, fd, SIGKILL,
		nullptr, 0));
	int err = errno;
	close(fd);
	if (rc < 0) {
		if (err == ESRCH)
			return B_BAD_TEAM_ID;
		return B_FROM_POSIX_ERROR(err);
	}
	return B_OK;
}

status_t
_get_team_usage_info(team_id team, int32 who, team_usage_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(team_usage_info))
		return B_BAD_VALUE;
	if (who != B_TEAM_USAGE_SELF && who != B_TEAM_USAGE_CHILDREN)
		return B_BAD_VALUE;
	if (team == B_CURRENT_TEAM)
		team = getpid();
	if (team == B_SYSTEM_TEAM)
		return KernelTeamUsage(who, info);
	if (team <= 0 || TaskIsKernel(team) || !TeamExists(team))
		return B_BAD_TEAM_ID;

	std::string stat;
	if (!ReadFile("/proc/" + std::to_string(team) + "/stat", &stat))
		return B_BAD_TEAM_ID;

	std::string state;
	std::vector<long long> nums;
	// utime/stime are nums[10]/[11]. cutime/cstime are [12]/[13].
	if (!StatNumbers(stat, &nums, &state) || nums.size() < 14)
		return B_BAD_TEAM_ID;

	const size_t userIndex = who == B_TEAM_USAGE_CHILDREN ? 12 : 10;
	const size_t kernelIndex = userIndex + 1;
	info->user_time = NonNegTicks(nums[userIndex]);
	info->kernel_time = NonNegTicks(nums[kernelIndex]);
	return B_OK;
}

status_t
_get_team_info(team_id id, team_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(team_info))
		return B_BAD_VALUE;
	if (id == B_CURRENT_TEAM)
		id = getpid();
	if (id == B_SYSTEM_TEAM)
		return FillKernelTeam(info);
	if (id <= 0 || TaskIsKernel(id) || !TeamExists(id))
		return B_BAD_TEAM_ID;

	std::string stat;
	std::string status;
	std::string cmdline;
	if (!ReadFile("/proc/" + std::to_string(id) + "/stat", &stat))
		return B_BAD_TEAM_ID;
	ReadFile("/proc/" + std::to_string(id) + "/status", &status);
	ReadFile("/proc/" + std::to_string(id) + "/cmdline", &cmdline);

	std::string state;
	std::vector<long long> nums;
	if (!StatNumbers(stat, &nums, &state) || nums.size() < 19)
		return B_BAD_TEAM_ID;

	memset(info, 0, sizeof(*info));
	info->team = id;
	info->debugger_nub_thread = -1;
	info->debugger_nub_port = -1;
	info->parent = static_cast<team_id>(nums[0]);
	info->group_id = static_cast<pid_t>(nums[1]);
	info->session_id = static_cast<pid_t>(nums[2]);
	info->start_time = NonNegTicks(nums[18]);
	snprintf(info->name, sizeof(info->name), "%s", CommOf(stat).c_str());

	info->argc = 0;
	std::string args;
	for (size_t i = 0; i < cmdline.size();) {
		if (cmdline[i] == '\0') {
			i++;
			continue;
		}
		if (info->argc > 0)
			args.push_back(' ');
		while (i < cmdline.size() && cmdline[i] != '\0')
			args.push_back(cmdline[i++]);
		info->argc++;
	}
	if (args.empty()) {
		// Zombie, or a process that cleared argv. Kernel threads do not
		// reach here. comm is 15 characters; that is still a name.
		std::string comm;
		if (!ReadComm(id, &comm)) {
			if (info->name[0] != '\0')
				comm = info->name;
			else
				comm = "team";
		}
		args = comm;
		info->argc = 1;
	}
	snprintf(info->args, sizeof(info->args), "%s", args.c_str());

	auto field = status.find("Threads:");
	if (field != std::string::npos)
		info->thread_count = atoi(status.c_str() + field + strlen("Threads:"));

	field = status.find("Uid:");
	if (field != std::string::npos) {
		unsigned real = 0;
		unsigned effective = 0;
		sscanf(status.c_str() + field + 4, "%u %u", &real, &effective);
		info->real_uid = real;
		info->uid = effective;
	}
	field = status.find("Gid:");
	if (field != std::string::npos) {
		unsigned real = 0;
		unsigned effective = 0;
		sscanf(status.c_str() + field + 4, "%u %u", &real, &effective);
		info->real_gid = real;
		info->gid = effective;
	}

	std::string maps;
	if (ReadFile("/proc/" + std::to_string(id) + "/maps", &maps)) {
		std::istringstream lines(maps);
		std::string line;
		while (std::getline(lines, line)) {
			if (line.empty())
				continue;
			info->area_count++;
			if (line.find(" r-x") != std::string::npos
				|| line.find(" rwx") != std::string::npos) {
				if (line.find('/') != std::string::npos)
					info->image_count++;
			}
		}
	}
	return B_OK;
}

status_t
_get_next_team_info(int32* cookie, team_info* info, size_t size)
{
	if (cookie == nullptr || info == nullptr || size != sizeof(team_info))
		return B_BAD_VALUE;

	// Cookie 0 returns the kernel team once and becomes -1, so the next
	// call starts at pid 0 and the first user team is the lowest user
	// pid. A positive cookie continues after that pid. Other PF_KTHREAD
	// tasks are threads of team 2, not teams of their own. If kthreadd
	// is missing, the walk is only user processes.
	if (*cookie == 0) {
		status_t error = _get_team_info(B_SYSTEM_TEAM, info, size);
		if (error == B_OK) {
			*cookie = -1;
			return B_OK;
		}
	}

	int32 floor = *cookie < 0 ? 0 : *cookie;
	pid_t next = 0;
	status_t scan = NextProcPid(floor,
		[](pid_t pid) { return !TaskIsKernel(pid); }, &next);
	if (scan == B_BAD_VALUE)
		return B_BAD_TEAM_ID;
	if (scan != B_OK)
		return scan;
	*cookie = next;
	return _get_team_info(next, info, size);
}

int
send_signal(thread_id threadID, unsigned int signal)
{
	if (threadID <= 0)
		return B_BAD_THREAD_ID;
	// tgkill only delivers inside this thread group. A kernel tid would
	// come back ESRCH (B_BAD_THREAD_ID) and must not be signalled.
	if (ClassifyTask(threadID) == TaskKind::Kernel)
		return B_NOT_ALLOWED;
	if (syscall(SYS_tgkill, getpid(), threadID, signal) < 0) {
		if (errno == ESRCH)
			return B_BAD_THREAD_ID;
		return B_FROM_POSIX_ERROR(errno);
	}
	return B_OK;
}

// One byte on the ready pipe, then the resume byte. A jail failure writes
// 1 and the errno on the status pipe and does not exec. An unsandboxed
// child writes 0 and then blocks on the resume byte, as before.
[[noreturn]] static void
ExecSuspended(int resumeRead, int statusWrite, int readyWrite,
	const kanso::JailPod* pod, const char* path, char* const* argv,
	char* const* envp)
{
	if (pod != nullptr && pod->active) {
		if (kanso::JailEnter(pod) != 0) {
			int err = errno;
			if (err == 0)
				err = EIO;
			char fail = 1;
			ssize_t w;
			do {
				w = write(readyWrite, &fail, 1);
			} while (w < 0 && errno == EINTR);
			const char* cursor = reinterpret_cast<const char*>(&err);
			size_t left = sizeof(err);
			while (left > 0) {
				ssize_t n = write(statusWrite, cursor, left);
				if (n < 0) {
					if (errno == EINTR)
						continue;
					break;
				}
				cursor += n;
				left -= static_cast<size_t>(n);
			}
			_exit(127);
		}
	}
	char ok = 0;
	ssize_t readyWrote;
	do {
		readyWrote = write(readyWrite, &ok, 1);
	} while (readyWrote < 0 && errno == EINTR);
	close(readyWrite);

	char byte = 0;
	for (;;) {
		ssize_t n = read(resumeRead, &byte, 1);
		if (n == 1)
			break;
		if (n == 0 || errno != EINTR)
			_exit(127);
	}
	close(resumeRead);
	execve(path, argv, envp);
	int err = errno;
	const char* cursor = reinterpret_cast<const char*>(&err);
	size_t left = sizeof(err);
	while (left > 0) {
		ssize_t n = write(statusWrite, cursor, left);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		cursor += n;
		left -= static_cast<size_t>(n);
	}
	_exit(127);
}

thread_id
load_image(int32 argc, const char** argv, const char** env)
{
	if (argc < 1 || argv == nullptr || argv[0] == nullptr || argv[0][0] == '\0'
		|| env == nullptr) {
		return B_BAD_VALUE;
	}
	for (int32 i = 0; i < argc; i++) {
		if (argv[i] == nullptr)
			return B_BAD_VALUE;
	}

	if (access(argv[0], X_OK) != 0)
		return B_FROM_POSIX_ERROR(errno);

	try {
		std::vector<std::string> argStore(static_cast<size_t>(argc));
		std::vector<char*> argPtrs(static_cast<size_t>(argc) + 1);
		for (int32 i = 0; i < argc; i++) {
			argStore[static_cast<size_t>(i)] = argv[i];
			argPtrs[static_cast<size_t>(i)] =
				argStore[static_cast<size_t>(i)].data();
		}
		argPtrs[static_cast<size_t>(argc)] = nullptr;

		std::vector<std::string> envStore;
		for (int32 i = 0; env[i] != nullptr; i++)
			envStore.emplace_back(env[i]);

		// A catalog binary is never executed here: the child asks
		// kanso-jaild to build its jail (JAIL-001). An unreadable catalog
		// refuses the launch.
		std::string jailRequest;
		{
			std::string jailId;
			int listed = kanso::JailCatalogId(argPtrs[0], kanso::kSandboxCatalog,
				&jailId);
			if (listed < 0)
				return B_FROM_POSIX_ERROR(errno == 0 ? EIO : errno);
			if (listed > 0 && !kanso::JailRequestText(jailId, argc - 1,
					argv + 1, &jailRequest))
				return B_BAD_VALUE;
		}

		std::vector<char*> envPtrs(envStore.size() + 1);
		for (size_t i = 0; i < envStore.size(); i++)
			envPtrs[i] = envStore[i].data();
		envPtrs[envStore.size()] = nullptr;

		int resumePipe[2] = {-1, -1};
		int statusPipe[2] = {-1, -1};
		int readyPipe[2] = {-1, -1};
		if (pipe2(resumePipe, O_CLOEXEC) != 0)
			return B_FROM_POSIX_ERROR(errno);
		if (pipe2(statusPipe, O_CLOEXEC) != 0) {
			int err = errno;
			close(resumePipe[0]);
			close(resumePipe[1]);
			return B_FROM_POSIX_ERROR(err);
		}
		if (pipe2(readyPipe, O_CLOEXEC) != 0) {
			int err = errno;
			close(resumePipe[0]);
			close(resumePipe[1]);
			close(statusPipe[0]);
			close(statusPipe[1]);
			return B_FROM_POSIX_ERROR(err);
		}

		pid_t pid = fork();
		if (pid < 0) {
			int err = errno;
			close(resumePipe[0]);
			close(resumePipe[1]);
			close(statusPipe[0]);
			close(statusPipe[1]);
			close(readyPipe[0]);
			close(readyPipe[1]);
			return B_FROM_POSIX_ERROR(err);
		}
		if (pid == 0) {
			close(resumePipe[1]);
			close(statusPipe[0]);
			close(readyPipe[0]);
			if (!jailRequest.empty()) {
				kanso::JailClientRun(resumePipe[0], statusPipe[1], readyPipe[1],
					jailRequest.data(), jailRequest.size());
			}
			ExecSuspended(resumePipe[0], statusPipe[1], readyPipe[1], nullptr,
				argPtrs[0], argPtrs.data(), envPtrs.data());
		}

		close(resumePipe[0]);
		close(statusPipe[1]);
		close(readyPipe[1]);
		char ready = 0;
		ssize_t nr;
		do {
			nr = read(readyPipe[0], &ready, 1);
		} while (nr < 0 && errno == EINTR);
		close(readyPipe[0]);
		if (nr != 1 || ready != 0) {
			int err = EIO;
			if (ready == 1) {
				int childErr = 0;
				size_t got = 0;
				while (got < sizeof(childErr)) {
					ssize_t n = read(statusPipe[0],
						reinterpret_cast<char*>(&childErr) + got,
						sizeof(childErr) - got);
					if (n == 0)
						break;
					if (n < 0) {
						if (errno == EINTR)
							continue;
						break;
					}
					got += static_cast<size_t>(n);
				}
				if (got == sizeof(childErr) && childErr != 0)
					err = childErr;
			}
			close(resumePipe[1]);
			close(statusPipe[0]);
			kill(pid, SIGKILL);
			waitpid(pid, nullptr, 0);
			return B_FROM_POSIX_ERROR(err);
		}
		int pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
		if (pidfd < 0) {
			int err = errno;
			close(resumePipe[1]);
			close(statusPipe[0]);
			kill(pid, SIGKILL);
			waitpid(pid, nullptr, 0);
			return B_FROM_POSIX_ERROR(err);
		}

		auto image = std::make_shared<LoadedImage>();
		image->pid = pid;
		image->resumeWrite = resumePipe[1];
		image->statusRead = statusPipe[0];
		image->pidfd = pidfd;
		// A collected image kept for wait_for_thread may hold this
		// (reused) pid. The live child wins.
		if (auto stale = Images().Lookup(pid)) {
			std::lock_guard<std::mutex> lock(stale->mu);
			if (stale->collected)
				Images().RemoveIf(pid, stale.get());
		}
		if (!Images().AddWithId(pid, image)) {
			kill(pid, SIGKILL);
			waitpid(pid, nullptr, 0);
			return B_NO_MORE_TEAMS;
		}
		return pid;
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}
