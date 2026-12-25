#include "core/tests/TestTime.h"
#include <OS.h>

#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct Alarm {
	explicit Alarm(unsigned seconds) { alarm(ScaledSeconds(seconds)); }
	~Alarm() { alarm(0); }
};

bigtime_t
Mono()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<bigtime_t>(ts.tv_sec) * 1000000
		+ ts.tv_nsec / 1000;
}

void
OnUsr1(int)
{
}

class Usr1 {
public:
	Usr1()
	{
		struct sigaction action;
		memset(&action, 0, sizeof(action));
		action.sa_handler = OnUsr1;
		sigemptyset(&action.sa_mask);
		sigaction(SIGUSR1, &action, &fOld);
	}
	~Usr1() { sigaction(SIGUSR1, &fOld, nullptr); }

private:
	struct sigaction fOld;
};

}  // namespace

TEST(L3_Sem, CountingAndErrors)
{
	EXPECT_LT(create_sem(-1, "nope"), 0);

	sem_id sem = create_sem(2, nullptr);
	ASSERT_GT(sem, 0);
	sem_info info;
	ASSERT_EQ(get_sem_info(sem, &info), B_OK);
	EXPECT_STREQ(info.name, "unnamed semaphore");
	EXPECT_EQ(info.count, 2);
	EXPECT_EQ(info.team, getpid());

	ASSERT_EQ(acquire_sem(sem), B_OK);
	int32 count = 0;
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 1);
	ASSERT_EQ(get_sem_info(sem, &info), B_OK);
	EXPECT_EQ(info.latest_holder, find_thread(nullptr));

	ASSERT_EQ(acquire_sem_etc(sem, 0, 0, 0), B_BAD_VALUE);
	ASSERT_EQ(acquire_sem_etc(sem, 1,
		B_RELATIVE_TIMEOUT | B_ABSOLUTE_TIMEOUT, 1000), B_BAD_VALUE);
	ASSERT_EQ(get_sem_count(sem, nullptr), B_BAD_VALUE);
	ASSERT_EQ(acquire_sem(-1), B_BAD_SEM_ID);
	ASSERT_EQ(delete_sem(sem), B_OK);
	ASSERT_EQ(delete_sem(sem), B_BAD_SEM_ID);

	int32 cookie = 0;
	bool saw = false;
	sem_id kept = create_sem(1, "listed");
	ASSERT_GT(kept, 0);
	for (;;) {
		sem_info next;
		status_t status = get_next_sem_info(B_CURRENT_TEAM, &cookie, &next);
		if (status != B_OK)
			break;
		if (next.sem == kept)
			saw = true;
	}
	EXPECT_TRUE(saw);
	delete_sem(kept);
}

TEST(L3_Sem, TimeoutsWouldBlockAndNegativeCount)
{
	sem_id sem = create_sem(0, "timed");
	ASSERT_GT(sem, 0);
	EXPECT_EQ(acquire_sem_etc(sem, 1, B_RELATIVE_TIMEOUT, 0), B_WOULD_BLOCK);
	EXPECT_EQ(acquire_sem_etc(sem, 1, B_ABSOLUTE_TIMEOUT, -1), B_TIMED_OUT);

	auto start = std::chrono::steady_clock::now();
	status_t status = acquire_sem_etc(sem, 1, B_RELATIVE_TIMEOUT, 80000);
	auto elapsed = std::chrono::steady_clock::now() - start;
	EXPECT_EQ(status, B_TIMED_OUT);
	EXPECT_GE(elapsed, std::chrono::milliseconds(50));
	EXPECT_LT(elapsed, std::chrono::milliseconds(2000));

	start = std::chrono::steady_clock::now();
	status = acquire_sem_etc(sem, 1, B_ABSOLUTE_TIMEOUT, Mono() + 80000);
	elapsed = std::chrono::steady_clock::now() - start;
	EXPECT_EQ(status, B_TIMED_OUT);
	EXPECT_GE(elapsed, std::chrono::milliseconds(50));
	EXPECT_LT(elapsed, std::chrono::milliseconds(2000));

	std::atomic<int> waiting{0};
	std::thread blocker([&] {
		waiting.store(1);
		acquire_sem(sem);
	});
	while (waiting.load() == 0)
		std::this_thread::yield();
	int32 count = 0;
	for (int i = 0; i < 1000 && count != -1; i++) {
		get_sem_count(sem, &count);
		std::this_thread::yield();
	}
	EXPECT_EQ(count, -1);
	release_sem(sem);
	blocker.join();
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 0);
	delete_sem(sem);
}

TEST(L3_Sem, FifoLargeRequestBlocksSmaller)
{
	Alarm alarm(5);
	sem_id sem = create_sem(0, "fifo");
	ASSERT_GT(sem, 0);
	std::atomic<int> a{0};
	std::atomic<int> b{0};
	std::thread big([&] {
		ASSERT_EQ(acquire_sem_etc(sem, 5, 0, 0), B_OK);
		a.store(1);
	});
	int32 count = 0;
	for (int i = 0; i < 2000 && count != -5; i++) {
		get_sem_count(sem, &count);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(count, -5);
	std::thread small([&] {
		ASSERT_EQ(acquire_sem_etc(sem, 1, 0, 0), B_OK);
		b.store(1);
	});
	for (int i = 0; i < 2000 && count != -6; i++) {
		get_sem_count(sem, &count);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(count, -6);

	ASSERT_EQ(release_sem_etc(sem, 2, 0), B_OK);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	EXPECT_EQ(a.load(), 0);
	EXPECT_EQ(b.load(), 0);

	ASSERT_EQ(release_sem_etc(sem, 3, 0), B_OK);
	for (int i = 0; i < 2000 && a.load() == 0; i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	EXPECT_EQ(a.load(), 1);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	EXPECT_EQ(b.load(), 0);

	ASSERT_EQ(release_sem(sem), B_OK);
	big.join();
	small.join();
	EXPECT_EQ(b.load(), 1);
	delete_sem(sem);
}

TEST(L3_Sem, ReleaseFlags)
{
	sem_id sem = create_sem(0, "rel");
	ASSERT_GT(sem, 0);
	EXPECT_EQ(release_sem_etc(sem, 0, B_RELEASE_ALL), B_OK);
	int32 count = 0;
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 0);

	std::atomic<status_t> got{B_OK};
	std::thread waiter([&] {
		got.store(acquire_sem(sem));
	});
	for (int i = 0; i < 1000; i++) {
		get_sem_count(sem, &count);
		if (count < 0)
			break;
		std::this_thread::yield();
	}
	ASSERT_LT(count, 0);
	ASSERT_EQ(release_sem_etc(sem, -7, B_RELEASE_ALL), B_OK);
	waiter.join();
	EXPECT_EQ(got.load(), -7);
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 0);

	std::atomic<int> done{0};
	std::thread one([&] {
		ASSERT_EQ(acquire_sem(sem), B_OK);
		done.store(1);
	});
	for (int i = 0; i < 1000 && done.load() == 0; i++) {
		get_sem_count(sem, &count);
		if (count < 0)
			break;
		std::this_thread::yield();
	}
	ASSERT_EQ(release_sem_etc(sem, 5, B_RELEASE_IF_WAITING_ONLY), B_OK);
	one.join();
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 0);

	ASSERT_EQ(release_sem_etc(sem, 4, B_DO_NOT_RESCHEDULE), B_OK);
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 4);
	delete_sem(sem);
}

TEST(L3_Sem, DeleteWakesWaiters)
{
	Alarm alarm(5);
	sem_id sem = create_sem(0, "del");
	ASSERT_GT(sem, 0);
	constexpr int kWaiters = 3;
	std::atomic<int> results[kWaiters];
	std::vector<std::thread> threads;
	for (int i = 0; i < kWaiters; i++) {
		results[i].store(0);
		threads.emplace_back([&, i] {
			uint32 flags = 0;
			bigtime_t timeout = 0;
			if (i == kWaiters - 1) {
				flags = B_RELATIVE_TIMEOUT;
				timeout = 5000000;
			}
			results[i].store(acquire_sem_etc(sem, 1, flags, timeout));
		});
	}
	int32 count = 0;
	for (int i = 0; i < 2000 && count != -kWaiters; i++) {
		get_sem_count(sem, &count);
		std::this_thread::yield();
	}
	ASSERT_EQ(count, -kWaiters);
	auto start = std::chrono::steady_clock::now();
	ASSERT_EQ(delete_sem(sem), B_OK);
	for (auto& thread : threads)
		thread.join();
	auto elapsed = std::chrono::steady_clock::now() - start;
	EXPECT_LT(elapsed, std::chrono::milliseconds(1000));
	for (int i = 0; i < kWaiters; i++)
		EXPECT_EQ(results[i].load(), B_BAD_SEM_ID);
}

TEST(L3_Sem, InterruptFlag)
{
	Alarm alarm(5);
	Usr1 guard;
	sem_id sem = create_sem(0, "intr");
	ASSERT_GT(sem, 0);

	std::atomic<pthread_t> self{};
	std::atomic<int> ready{0};
	std::atomic<status_t> result{B_OK};
	std::thread waiter([&] {
		self.store(pthread_self());
		ready.store(1);
		result.store(acquire_sem_etc(sem, 1, B_CAN_INTERRUPT,
			B_INFINITE_TIMEOUT));
	});
	while (ready.load() == 0)
		std::this_thread::yield();
	int32 count = 0;
	for (int i = 0; i < 1000 && count != -1; i++) {
		get_sem_count(sem, &count);
		std::this_thread::yield();
	}
	ASSERT_EQ(count, -1);
	auto start = std::chrono::steady_clock::now();
	while (result.load() == B_OK
		&& std::chrono::steady_clock::now() - start < std::chrono::seconds(1)) {
		pthread_kill(self.load(), SIGUSR1);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	waiter.join();
	EXPECT_EQ(result.load(), B_INTERRUPTED);

	ready.store(0);
	result.store(1);
	std::thread patient([&] {
		self.store(pthread_self());
		ready.store(1);
		result.store(acquire_sem(sem));
	});
	while (ready.load() == 0)
		std::this_thread::yield();
	for (int i = 0; i < 1000; i++) {
		get_sem_count(sem, &count);
		if (count == -1)
			break;
		std::this_thread::yield();
	}
	ASSERT_EQ(count, -1);
	for (int i = 0; i < 10; i++) {
		pthread_kill(self.load(), SIGUSR1);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	EXPECT_EQ(result.load(), 1);
	ASSERT_EQ(release_sem(sem), B_OK);
	patient.join();
	EXPECT_EQ(result.load(), B_OK);
	delete_sem(sem);
}

TEST(L3_Sem, TimedAcquireUnitRelease)
{
	// BLooper::Lock takes its sem with a timeout (the FIFO path) and Unlock
	// gives it back with plain release_sem (the lock-free path). A FIFO
	// waiter that links after another acquire cleared FIFO mode must still
	// be woken by that lock-free release.
	Alarm alarm(20);
	constexpr int kThreads = 8;
	constexpr int kIters = 20000;
	sem_id sem = create_sem(1, "timed-unit");
	ASSERT_GT(sem, 0);
	std::atomic<int> inside{0};
	std::atomic<bool> overlap{false};
	std::vector<std::thread> threads;
	threads.reserve(kThreads);
	for (int t = 0; t < kThreads; t++) {
		threads.emplace_back([sem, &inside, &overlap] {
			for (int i = 0; i < kIters; i++) {
				ASSERT_EQ(acquire_sem_etc(sem, 1, B_RELATIVE_TIMEOUT,
					B_INFINITE_TIMEOUT), B_OK);
				if (inside.fetch_add(1) != 0)
					overlap.store(true);
				inside.fetch_sub(1);
				ASSERT_EQ(release_sem(sem), B_OK);
			}
		});
	}
	for (auto& thread : threads)
		thread.join();
	EXPECT_FALSE(overlap.load());
	int32 count = 0;
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 1);
	delete_sem(sem);
}

TEST(L3_Sem, Stress32x10k)
{
	// Hang fence. A deadlock trips SIGALRM. The run itself has to finish
	// inside this window; the implementation is not allowed to need longer.
	Alarm alarm(10);
	constexpr int kThreads = 32;
	constexpr int kIters = 10000;
	sem_id sem = create_sem(1, "stress");
	ASSERT_GT(sem, 0);
	std::vector<std::thread> threads;
	threads.reserve(kThreads);
	for (int t = 0; t < kThreads; t++) {
		threads.emplace_back([sem] {
			for (int i = 0; i < kIters; i++) {
				ASSERT_EQ(acquire_sem(sem), B_OK);
				ASSERT_EQ(release_sem(sem), B_OK);
			}
		});
	}
	for (auto& thread : threads)
		thread.join();
	int32 count = 0;
	ASSERT_EQ(get_sem_count(sem, &count), B_OK);
	EXPECT_EQ(count, 1);
	delete_sem(sem);
}
