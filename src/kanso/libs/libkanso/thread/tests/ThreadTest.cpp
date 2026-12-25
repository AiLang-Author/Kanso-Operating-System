#include "core/tests/TestTime.h"
#include <OS.h>
#include <image.h>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <sys/wait.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

extern char** environ;

namespace {

struct Alarm {
	explicit Alarm(unsigned seconds) { alarm(ScaledSeconds(seconds)); }
	~Alarm() { alarm(0); }
};

pid_t
Tid()
{
	return static_cast<pid_t>(syscall(SYS_gettid));
}

status_t
ReturnCode(void* data)
{
	return static_cast<status_t>(reinterpret_cast<intptr_t>(data));
}

status_t
RenameVisible(void* data)
{
	auto* name = static_cast<std::string*>(data);
	thread_info info;
	if (get_thread_info(find_thread(nullptr), &info) != B_OK)
		return B_ERROR;
	*name = info.name;
	return B_OK;
}

status_t
SelfSuspend(void* gate)
{
	auto* phase = static_cast<std::atomic<int>*>(gate);
	phase->store(1);
	status_t status = suspend_thread(find_thread(nullptr));
	phase->store(2);
	return status;
}

status_t
KillSelf(void*)
{
	return kill_thread(find_thread(nullptr));
}

status_t
BlockOnSem(void* data)
{
	return acquire_sem(*static_cast<sem_id*>(data));
}

struct KillMark {
	sem_id sem = -1;
	std::atomic<bool> ran{false};
};

status_t
BlockThenMark(void* data)
{
	auto* mark = static_cast<KillMark*>(data);
	acquire_sem(mark->sem);
	mark->ran.store(true);
	return B_OK;
}

status_t
CountExit(void* data)
{
	static_cast<std::atomic<int>*>(data)->fetch_add(1);
	return B_OK;
}

status_t
HoldUntilFlag(void* data)
{
	while (static_cast<std::atomic<int>*>(data)->load() == 0)
		std::this_thread::yield();
	return B_OK;
}

status_t
SleepForever(void*)
{
	for (;;)
		std::this_thread::sleep_for(std::chrono::seconds(30));
	return B_OK;
}

status_t
TakeTwo(void* data)
{
	auto* phase = static_cast<std::atomic<int>*>(data);
	while (phase->load() < 1)
		std::this_thread::yield();
	receive_data(nullptr, nullptr, 0);
	phase->store(2);
	while (phase->load() < 3)
		std::this_thread::yield();
	receive_data(nullptr, nullptr, 0);
	return B_OK;
}

status_t
ReceiveOne(void* data)
{
	auto* out = static_cast<int32*>(data);
	thread_id from = -1;
	char buf[8] = {};
	int32 code = receive_data(&from, buf, sizeof(buf));
	if (code < 0 && code != -5)
		return code;
	*out = code;
	return from > 0 ? B_OK : B_ERROR;
}

}  // namespace

TEST(L2_Thread, FindMainAndPriorityRoundTrip)
{
	thread_id self = find_thread(nullptr);
	EXPECT_EQ(self, Tid());

	thread_info info;
	ASSERT_EQ(get_thread_info(self, &info), B_OK);
	EXPECT_EQ(info.thread, self);
	EXPECT_EQ(info.team, getpid());

	const int32 first = B_URGENT_DISPLAY_PRIORITY;
	int32 previous = set_thread_priority(self, first);
	EXPECT_EQ(previous, B_NORMAL_PRIORITY);
	previous = set_thread_priority(self, B_DISPLAY_PRIORITY);
	EXPECT_EQ(previous, first);
	ASSERT_EQ(get_thread_info(self, &info), B_OK);
	EXPECT_EQ(info.priority, B_DISPLAY_PRIORITY);

	previous = set_thread_priority(self, B_REAL_TIME_DISPLAY_PRIORITY);
	EXPECT_EQ(previous, B_DISPLAY_PRIORITY);
	ASSERT_EQ(get_thread_info(self, &info), B_OK);
	EXPECT_EQ(info.priority, B_REAL_TIME_DISPLAY_PRIORITY);

	set_thread_priority(self, B_NORMAL_PRIORITY);
}

TEST(L2_Thread, SpawnRenameResumeWait1000)
{
	Alarm alarm(30);
	for (int i = 0; i < 1000; i++) {
		thread_id id = spawn_thread(ReturnCode, "brief", B_LOW_PRIORITY,
			reinterpret_cast<void*>(intptr_t{42}));
		ASSERT_GT(id, 0) << i;
		char name[64];
		snprintf(name, sizeof(name), "kanso-loop-name-%04d-extended", i);
		ASSERT_EQ(rename_thread(id, name), B_OK);
		ASSERT_EQ(find_thread(name), id);
		ASSERT_EQ(resume_thread(id), B_OK);
		status_t status = -1;
		ASSERT_EQ(wait_for_thread(id, &status), B_OK);
		ASSERT_EQ(status, 42);
		EXPECT_EQ(find_thread(name), B_NAME_NOT_FOUND);
	}
}

TEST(L2_Thread, WaitResumesSuspendedThread)
{
	thread_id id = spawn_thread(ReturnCode, "still-suspended", B_NORMAL_PRIORITY,
		reinterpret_cast<void*>(intptr_t{7}));
	ASSERT_GT(id, 0);
	thread_info info;
	ASSERT_EQ(get_thread_info(id, &info), B_OK);
	EXPECT_EQ(info.state, B_THREAD_SUSPENDED);

	status_t status = -1;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(status, 7);
	EXPECT_EQ(wait_for_thread(id, &status), B_BAD_THREAD_ID);
}

TEST(L2_Thread, ResumeRunningIsBadState)
{
	std::atomic<int> release{0};
	thread_id id = spawn_thread(HoldUntilFlag, "hold", B_NORMAL_PRIORITY,
		&release);
	ASSERT_GT(id, 0);
	ASSERT_EQ(resume_thread(id), B_OK);
	EXPECT_EQ(resume_thread(id), B_BAD_THREAD_STATE);
	release.store(1);
	status_t status = -1;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(resume_thread(id), B_BAD_THREAD_ID);
}

TEST(L2_Thread, SuspendSelfAndOther)
{
	std::atomic<int> phase{0};
	thread_id id = spawn_thread(SelfSuspend, "self-suspend", B_NORMAL_PRIORITY,
		&phase);
	ASSERT_GT(id, 0);
	ASSERT_EQ(resume_thread(id), B_OK);
	while (phase.load() == 0)
		std::this_thread::yield();

	thread_info info;
	for (int i = 0; i < 1000 && phase.load() == 1; i++) {
		if (get_thread_info(id, &info) == B_OK && info.state == B_THREAD_SUSPENDED)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(get_thread_info(id, &info), B_OK);
	EXPECT_EQ(info.state, B_THREAD_SUSPENDED);
	EXPECT_EQ(suspend_thread(id), B_NOT_SUPPORTED);
	ASSERT_EQ(resume_thread(id), B_OK);
	status_t status = -1;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(status, B_OK);
	EXPECT_EQ(phase.load(), 2);
}

TEST(L2_Thread, FullNameAndKernelComm)
{
	const char* full = "abcdefghijklmnopqrstuvwxyz0123456789";
	std::string seen;
	thread_id id = spawn_thread(RenameVisible, "x", B_NORMAL_PRIORITY, &seen);
	ASSERT_GT(id, 0);
	ASSERT_EQ(rename_thread(id, full), B_OK);
	ASSERT_EQ(resume_thread(id), B_OK);
	status_t status = -1;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(status, B_OK);
	EXPECT_EQ(seen, std::string(full).substr(0, B_OS_NAME_LENGTH - 1));

	thread_id id2 = spawn_thread(SleepForever, "comm", B_NORMAL_PRIORITY,
		nullptr);
	ASSERT_GT(id2, 0);
	ASSERT_EQ(rename_thread(id2, full), B_OK);
	std::string path = "/proc/self/task/" + std::to_string(id2) + "/comm";
	FILE* file = fopen(path.c_str(), "re");
	ASSERT_NE(file, nullptr);
	char comm[64] = {};
	ASSERT_NE(fgets(comm, sizeof(comm), file), nullptr);
	fclose(file);
	comm[strcspn(comm, "\n")] = '\0';
	EXPECT_EQ(std::string(comm), std::string(full).substr(0, 15));
	ASSERT_EQ(find_thread(full), id2);
	kill_thread(id2);
	wait_for_thread(id2, &status);
}

TEST(L2_Thread, KillWakesWaiterAndKillSelf)
{
	Alarm alarm(5);
	sem_id sem = create_sem(0, "kill-block");
	ASSERT_GT(sem, 0);
	thread_id id = spawn_thread(BlockOnSem, "victim", B_NORMAL_PRIORITY, &sem);
	ASSERT_GT(id, 0);
	ASSERT_EQ(resume_thread(id), B_OK);
	int32 count = 0;
	for (int i = 0; i < 1000 && count != -1; i++) {
		get_sem_count(sem, &count);
		std::this_thread::yield();
	}
	ASSERT_EQ(count, -1);
	ASSERT_EQ(kill_thread(id), B_OK);
	status_t status = 0;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(status, B_INTERRUPTED);
	EXPECT_EQ(wait_for_thread(id, &status), B_BAD_THREAD_ID);
	delete_sem(sem);

	thread_id self = spawn_thread(KillSelf, "suicide", B_NORMAL_PRIORITY, nullptr);
	ASSERT_GT(self, 0);
	ASSERT_EQ(resume_thread(self), B_OK);
	ASSERT_EQ(wait_for_thread(self, &status), B_OK);
	EXPECT_EQ(status, B_INTERRUPTED);
}

TEST(L2_Thread, KilledWaiterRunsNoMoreCode)
{
	// Haiku: a killed thread never returns to its own code. An app that
	// kills a worker parked on a sem relies on it; the worker must not go
	// on to take a window lock and die holding it.
	Alarm alarm(5);
	KillMark mark;
	mark.sem = create_sem(0, "kill-mark");
	ASSERT_GT(mark.sem, 0);
	thread_id id = spawn_thread(BlockThenMark, "victim", B_NORMAL_PRIORITY,
		&mark);
	ASSERT_GT(id, 0);
	ASSERT_EQ(resume_thread(id), B_OK);
	int32 count = 0;
	for (int i = 0; i < 1000 && count != -1; i++) {
		get_sem_count(mark.sem, &count);
		std::this_thread::yield();
	}
	ASSERT_EQ(count, -1);
	ASSERT_EQ(kill_thread(id), B_OK);
	status_t status = 0;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(status, B_INTERRUPTED);
	EXPECT_FALSE(mark.ran.load());
	delete_sem(mark.sem);
}

TEST(L2_Thread, Mailbox)
{
	int32 code = 0;
	thread_id id = spawn_thread(ReceiveOne, "inbox", B_NORMAL_PRIORITY, &code);
	ASSERT_GT(id, 0);
	const char payload[] = "hi";
	ASSERT_EQ(send_data(id, -5, payload, sizeof(payload)), B_OK);
	EXPECT_TRUE(has_data(id));
	status_t status = -1;
	ASSERT_EQ(resume_thread(id), B_OK);
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
	EXPECT_EQ(status, B_OK);
	EXPECT_EQ(code, -5);
	EXPECT_FALSE(has_data(-1));
	EXPECT_EQ(send_data(-1, 1, payload, 1), B_BAD_THREAD_ID);
}

TEST(L2_Thread, SenderBlocksUntilReceive)
{
	Alarm alarm(5);
	std::atomic<int> phase{0};
	thread_id id = spawn_thread(TakeTwo, "slot", B_NORMAL_PRIORITY, &phase);
	ASSERT_GT(id, 0);
	ASSERT_EQ(resume_thread(id), B_OK);
	ASSERT_EQ(send_data(id, 1, nullptr, 0), B_OK);

	std::atomic<int> sent{0};
	std::thread extra([&] {
		ASSERT_EQ(send_data(id, 2, nullptr, 0), B_OK);
		sent.store(1);
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	EXPECT_EQ(sent.load(), 0);
	phase.store(1);
	while (phase.load() < 2)
		std::this_thread::yield();
	extra.join();
	EXPECT_EQ(sent.load(), 1);
	phase.store(3);
	status_t status = -1;
	ASSERT_EQ(wait_for_thread(id, &status), B_OK);
}

TEST(L2_Thread, EnumerateAndSignal)
{
	thread_id self = find_thread(nullptr);
	int32 cookie = 0;
	bool saw = false;
	for (;;) {
		thread_info info;
		status_t status = get_next_thread_info(B_CURRENT_TEAM, &cookie, &info);
		if (status != B_OK)
			break;
		if (info.thread == self)
			saw = true;
	}
	EXPECT_TRUE(saw);
	EXPECT_EQ(send_signal(self, 0), B_OK);
	EXPECT_EQ(send_signal(-4, 0), B_BAD_THREAD_ID);
	EXPECT_EQ(wait_for_thread(self, nullptr), B_FROM_POSIX_ERROR(EDEADLK));
}

TEST(L2_Thread, FireAndForgetIsCapped)
{
	Alarm alarm(20);
	constexpr int kSpawn = 300;
	std::atomic<int> done{0};
	std::vector<thread_id> ids;
	ids.reserve(kSpawn);
	for (int i = 0; i < kSpawn; i++) {
		thread_id id = spawn_thread(CountExit, "ff", B_NORMAL_PRIORITY, &done);
		ASSERT_GT(id, 0);
		ASSERT_EQ(resume_thread(id), B_OK);
		ids.push_back(id);
	}
	while (done.load() < kSpawn)
		std::this_thread::yield();
	std::this_thread::sleep_for(std::chrono::milliseconds(100));

	int kept = 0;
	for (thread_id id : ids) {
		status_t status = -1;
		status_t wait = wait_for_thread(id, &status);
		if (wait == B_OK) {
			kept++;
			EXPECT_EQ(status, B_OK);
		} else {
			EXPECT_EQ(wait, B_BAD_THREAD_ID);
		}
	}
	EXPECT_EQ(kept, 64);
}

TEST(L2_Thread, TeamInfoKillAndLoadImage)
{
	team_info team;
	ASSERT_EQ(get_team_info(B_CURRENT_TEAM, &team), B_OK);
	EXPECT_EQ(team.team, getpid());
	EXPECT_GT(team.thread_count, 0);
	EXPECT_GT(team.argc, 0);

	int32 cookie = 0;
	bool sawSelf = false;
	for (;;) {
		team_info info;
		status_t status = get_next_team_info(&cookie, &info);
		if (status != B_OK) {
			EXPECT_EQ(status, B_BAD_TEAM_ID);
			break;
		}
		if (info.team == getpid())
			sawSelf = true;
	}
	EXPECT_TRUE(sawSelf);

	EXPECT_EQ(kill_team(0), B_BAD_TEAM_ID);
	EXPECT_EQ(kill_team(-3), B_BAD_TEAM_ID);
	pid_t child = fork();
	ASSERT_GE(child, 0);
	if (child == 0)
		_exit(0);
	int wstatus = 0;
	ASSERT_EQ(waitpid(child, &wstatus, 0), child);
	EXPECT_EQ(kill_team(child), B_BAD_TEAM_ID);

	const char* yes[] = {"/bin/true", nullptr};
	thread_id image = load_image(1, yes, const_cast<const char**>(environ));
	ASSERT_GT(image, 0);
	thread_info imageInfo;
	EXPECT_EQ(get_thread_info(image, &imageInfo), B_OK);
	EXPECT_EQ(imageInfo.thread, image);
	EXPECT_EQ(imageInfo.team, image);
	EXPECT_EQ(imageInfo.state, B_THREAD_SUSPENDED);
	EXPECT_EQ(resume_thread(image), B_OK);
	EXPECT_EQ(resume_thread(image), B_BAD_THREAD_STATE);
	status_t status = -1;
	ASSERT_EQ(wait_for_thread(image, &status), B_OK);
	EXPECT_EQ(status, 0);

	const char* no[] = {"/bin/false", nullptr};
	image = load_image(1, no, const_cast<const char**>(environ));
	ASSERT_GT(image, 0);
	status = -1;
	ASSERT_EQ(wait_for_thread(image, &status), B_OK);
	EXPECT_EQ(status, 1);

	const char* missing[] = {"/no/such/kanso-executable", nullptr};
	thread_id bad = load_image(1, missing, const_cast<const char**>(environ));
	EXPECT_LT(bad, 0);

	EXPECT_EQ(load_image(0, yes, const_cast<const char**>(environ)), B_BAD_VALUE);
}

namespace {

// 'Z' for a zombie, 0 if the process is gone.
char
ProcState(pid_t pid)
{
	std::string path = "/proc/" + std::to_string(pid) + "/stat";
	FILE* file = fopen(path.c_str(), "r");
	if (file == nullptr)
		return 0;
	char line[512] = {};
	size_t got = fread(line, 1, sizeof(line) - 1, file);
	fclose(file);
	line[got] = '\0';
	const char* close = strrchr(line, ')');
	return close != nullptr && close[1] == ' ' ? close[2] : '?';
}

size_t
OpenFdCount()
{
	size_t count = 0;
	for (int fd = 0; fd < 1024; fd++) {
		if (fcntl(fd, F_GETFD) != -1)
			count++;
	}
	return count;
}

}  // namespace

// A resumed image that nobody waits for is collected when it exits: no
// zombie, the way Kanso drops a team (Tracker and Deskbar never wait).
TEST(L2_Thread, ResumedImageIsReapedWithoutWait)
{
	// Start the reaper thread first so its epoll fd is not counted.
	{
		const char* yes[] = {"/bin/true", nullptr};
		thread_id warm = load_image(1, yes, const_cast<const char**>(environ));
		ASSERT_GT(warm, 0);
		status_t ignored;
		ASSERT_EQ(wait_for_thread(warm, &ignored), B_OK);
	}
	size_t fdsBefore = OpenFdCount();

	const char* yes[] = {"/bin/true", nullptr};
	thread_id image = load_image(1, yes, const_cast<const char**>(environ));
	ASSERT_GT(image, 0);
	ASSERT_EQ(resume_thread(image), B_OK);

	char state = 'R';
	for (int i = 0; i < 200 && (state != 0 || OpenFdCount() != fdsBefore);
			i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
		state = ProcState(image);
	}
	EXPECT_EQ(state, 0) << "image " << image << " left as state " << state;
	// Its pipe and pidfd are closed once collected; only the status stays.
	EXPECT_EQ(OpenFdCount(), fdsBefore);

	thread_info info;
	EXPECT_EQ(get_thread_info(image, &info), B_BAD_THREAD_ID);
	// The exit status is kept for a late wait_for_thread, once.
	status_t status = -1;
	EXPECT_EQ(wait_for_thread(image, &status), B_OK);
	EXPECT_EQ(status, 0);
	EXPECT_EQ(wait_for_thread(image, &status), B_BAD_THREAD_ID);
}

// wait_for_thread and the reaper collect the same child exactly once.
TEST(L2_Thread, WaitRacesReaper)
{
	for (int i = 0; i < 20; i++) {
		const char* no[] = {"/bin/false", nullptr};
		thread_id image = load_image(1, no, const_cast<const char**>(environ));
		ASSERT_GT(image, 0);
		ASSERT_EQ(resume_thread(image), B_OK);
		status_t status = -1;
		ASSERT_EQ(wait_for_thread(image, &status), B_OK);
		EXPECT_EQ(status, 1);
		EXPECT_EQ(ProcState(image), 0);
	}
}

namespace {

struct ForkHammer {
	std::atomic<int> go{1};
	std::atomic<int> hits{0};
};

struct StopHammer {
	ForkHammer* hammer;
	std::vector<thread_id>* ids;
	~StopHammer()
	{
		hammer->go.store(0, std::memory_order_release);
		for (thread_id id : *ids) {
			status_t status = -1;
			wait_for_thread(id, &status);
		}
	}
};

status_t
HammerRename(void* data)
{
	auto* hammer = static_cast<ForkHammer*>(data);
	hammer->hits.fetch_add(1, std::memory_order_relaxed);
	while (hammer->go.load(std::memory_order_acquire) != 0) {
		status_t status = rename_thread(find_thread(nullptr), "fork-exit-name");
		if (status != B_OK)
			return status;
	}
	return B_OK;
}

}  // namespace

// fork() while threads are renaming, then exit() in the child while its
// own threads are still inside rename_thread. exit() runs static
// destructors. A signaled child is the SetKernelName fault: the thread
// table was destroyed under the thread that was naming itself, or the
// child kept the parent's locked table.
TEST(L2_Thread, ForkExitWhileThreadsStart)
{
	Alarm alarm(60);
	ForkHammer hammer;
	std::vector<thread_id> ids;
	StopHammer stop{&hammer, &ids};
	for (int i = 0; i < 4; i++) {
		thread_id id = spawn_thread(HammerRename, "fork-parent",
			B_NORMAL_PRIORITY, &hammer);
		ASSERT_GT(id, 0);
		ASSERT_EQ(resume_thread(id), B_OK);
		ids.push_back(id);
	}
	for (int i = 0; i < 2000 && hammer.hits.load() < 4; i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_GE(hammer.hits.load(), 4);

	for (int n = 0; n < 8; n++) {
		pid_t child = fork();
		ASSERT_GE(child, 0);
		if (child == 0) {
			int before = hammer.hits.load(std::memory_order_relaxed);
			for (int i = 0; i < 4; i++) {
				thread_id id = spawn_thread(HammerRename, "fork-child",
					B_NORMAL_PRIORITY, &hammer);
				if (id < 0)
					_exit(2);
				if (rename_thread(id, "fork-child-worker") != B_OK)
					_exit(3);
				if (resume_thread(id) != B_OK)
					_exit(4);
			}
			for (int i = 0; i < 2000
				&& hammer.hits.load(std::memory_order_relaxed) < before + 4;
				i++)
				usleep(1000);
			if (hammer.hits.load(std::memory_order_relaxed) < before + 4)
				_exit(5);
			if (rename_thread(find_thread(nullptr), "fork-child-main") != B_OK)
				_exit(6);
			// Still renaming. Destructors run; _exit would hide the bug.
			exit(0);
		}
		int wstatus = 0;
		ASSERT_EQ(waitpid(child, &wstatus, 0), child) << n;
		EXPECT_FALSE(WIFSIGNALED(wstatus))
			<< n << " signal " << WTERMSIG(wstatus);
		EXPECT_TRUE(WIFEXITED(wstatus)) << n;
		EXPECT_EQ(WEXITSTATUS(wstatus), 0) << n;
	}

	hammer.go.store(0, std::memory_order_release);
	for (thread_id id : ids) {
		status_t status = -1;
		EXPECT_EQ(wait_for_thread(id, &status), B_OK);
		EXPECT_EQ(status, B_OK);
	}
	ids.clear();
}
