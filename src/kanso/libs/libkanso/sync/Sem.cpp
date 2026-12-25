// Haiku semaphores. Counting matches kernel sem.cpp: FIFO when a thread
// actually blocks for a multi-count request, a timeout, or an interruptible
// wait; a large request at the head blocks smaller ones behind it; and
// get_sem_count goes negative by the outstanding request total.
//
// The unit acquire/release pair (the stress workload) stays off that queue.
// Once a waiter links, every later acquire has to link too, and each handoff
// takes a futex. A lock-free count does the same handoff with a CAS. Threads
// that do block on a unit count sleep on a grant futex, not on the FIFO
// list, so one late sleeper does not pin the rest of the run to the queue.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "core/CurrentTid.h"
#include "thread/team.h"
#include "core/IdTable.h"
#include "thread/Futex.h"

#include <OS.h>

#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace kanso {
void ArmThreadBlock(std::atomic<int32_t>* word);
void DisarmThreadBlock();
bool ThreadKillRequested();
}

namespace sem_detail {

// Waiter::word: kWaiting until handed off or failed, kWoken once it may run,
// kSleeping while blocked in the kernel. Only a sleeping waiter needs a
// futex wake, so a handoff to a spinning waiter costs no syscall. The kill
// path (ArmThreadBlock) stores kWoken and wakes, which this protocol accepts.
constexpr int32_t kWaiting = 0;
constexpr int32_t kWoken = 1;
constexpr int32_t kSleeping = 2;

// Pauses after a zero count before a unit acquire sleeps. Long enough that
// a releaser scheduled on another core is observed, short enough that a
// thread blocked on an empty semaphore does not spin for milliseconds.
constexpr int kUnitSpin = 4096;

inline void
CpuRelax()
{
#if defined(__x86_64__)
	__builtin_ia32_pause();
#endif
}

struct Waiter {
	int32 count = 0;
	std::atomic<int32_t> word{kWaiting};
	status_t status = B_OK;
	bool queued = false;
	Waiter* next = nullptr;
	Waiter* prev = nullptr;
};

// Userspace stand-in for the kernel per-semaphore spinlock. A sleeping mutex
// here puts every contended acquire and release on the futex path.
class SpinLock {
public:
	void Lock()
	{
		uint32_t spins = 0;
		for (;;) {
			if (fWord.load(std::memory_order_relaxed) == 0
				&& fWord.exchange(1, std::memory_order_acquire) == 0) {
				return;
			}
			CpuRelax();
			if (++spins >= 4096) {
				sched_yield();
				spins = 0;
			}
		}
	}

	void Unlock()
	{
		fWord.store(0, std::memory_order_release);
	}

private:
	std::atomic<uint32_t> fWord{0};
};

class SpinGuard {
public:
	explicit SpinGuard(SpinLock& lock)
		:
		fLock(&lock),
		fHeld(false)
	{
		lock.Lock();
		fHeld = true;
	}

	SpinGuard(SpinLock& lock, bool adopt)
		:
		fLock(&lock),
		fHeld(adopt)
	{
	}

	~SpinGuard()
	{
		if (fHeld)
			fLock->Unlock();
	}

	void unlock()
	{
		if (fHeld) {
			fLock->Unlock();
			fHeld = false;
		}
	}

	void lock()
	{
		if (!fHeld) {
			fLock->Lock();
			fHeld = true;
		}
	}

	SpinGuard(const SpinGuard&) = delete;
	SpinGuard& operator=(const SpinGuard&) = delete;

private:
	SpinLock* fLock;
	bool fHeld;
};

struct Semaphore {
	SpinLock mu;
	// Haiku count. Positive is available units. Negative is the sum of
	// FIFO requests plus unit parkers that already subtracted themselves.
	std::atomic<int32_t> count{0};
	int32 netCount = 0;
	// Nonzero once FIFO mode is on. Unit acquires must not barge ahead of
	// a queued request. Cleared when the queue drains.
	std::atomic<int32_t> waiters{0};
	// Threads inside the lock-free acquire/release section. Closing FIFO
	// mode waits for this to hit zero so the count is stable.
	std::atomic<int32_t> inflight{0};
	// Unit acquires that have observed count <= 0 and are still spinning.
	// Not in `count` yet. get_sem_count subtracts these.
	std::atomic<int32_t> spinners{0};
	// Unit acquires that subtracted themselves and are waiting for a grant
	// or for migration onto the FIFO queue.
	std::atomic<int32_t> parkers{0};
	std::atomic<int32_t> grants{0};
	std::atomic<int32_t> parkWord{0};
	// B_RELEASE_ALL / delete publishes a status here. Unit waiters return
	// it instead of succeeding a CAS.
	std::atomic<int32_t> specialGen{0};
	std::atomic<int32_t> specialStatus{0};
	// Set while parkers are moving onto the FIFO queue. Releases wait so
	// they cannot add units into a half-migrated queue.
	std::atomic<int32_t> migrating{0};
	std::string name;
	std::atomic<thread_id> latestHolder{0};
	team_id team = 0;
	sem_id id = -1;
	std::atomic<bool> deleted{false};
	Waiter* head = nullptr;
	Waiter* tail = nullptr;
	std::atomic<int32_t> spinBudget{2000};
};

kanso::IdTable<Semaphore>&
Sems()
{
	// Never destroyed: libbe's destructor still uses it, and can run after
	// this library's static destructors. The kernel frees it at exit.
	static kanso::IdTable<Semaphore>* table = new kanso::IdTable<Semaphore>;
	return *table;
}

struct SemPin {
	sem_id id = -1;
	std::shared_ptr<Semaphore> sem;
};

thread_local SemPin tSemPin;

Semaphore*
PinSemaphore(sem_id id)
{
	if (tSemPin.id == id && tSemPin.sem
		&& !tSemPin.sem->deleted.load(std::memory_order_acquire)) {
		return tSemPin.sem.get();
	}

	auto found = Sems().Lookup(id);
	if (!found) {
		if (tSemPin.id == id) {
			tSemPin.sem.reset();
			tSemPin.id = -1;
		}
		return nullptr;
	}
	tSemPin.sem = std::move(found);
	tSemPin.id = id;
	return tSemPin.sem.get();
}

void
DropPin(Semaphore* sem)
{
	if (tSemPin.sem.get() == sem) {
		tSemPin.sem.reset();
		tSemPin.id = -1;
	}
}

bool
LockLive(sem_id id, Semaphore** out)
{
	for (int attempt = 0; attempt < 2; attempt++) {
		Semaphore* sem = PinSemaphore(id);
		if (sem == nullptr)
			return false;
		sem->mu.Lock();
		if (!sem->deleted.load(std::memory_order_relaxed)) {
			*out = sem;
			return true;
		}
		sem->mu.Unlock();
		DropPin(sem);
	}
	return false;
}

void
Unlink(Semaphore* sem, Waiter* waiter)
{
	if (waiter->prev != nullptr)
		waiter->prev->next = waiter->next;
	else
		sem->head = waiter->next;
	if (waiter->next != nullptr)
		waiter->next->prev = waiter->prev;
	else
		sem->tail = waiter->prev;
	waiter->next = nullptr;
	waiter->prev = nullptr;
	waiter->queued = false;
	sem->waiters.store(sem->head != nullptr ? 1 : 0, std::memory_order_release);
}

void
Wake(Waiter* waiter, status_t status)
{
	waiter->status = status;
	if (waiter->word.exchange(kWoken, std::memory_order_acq_rel) == kSleeping)
		kanso::FutexWake(&waiter->word, 1);
}

void
RemoveFailedWaiter(Semaphore* sem, Waiter* waiter)
{
	if (!waiter->queued)
		return;
	Unlink(sem, waiter);
	sem->count.fetch_add(waiter->count, std::memory_order_relaxed);

	while (sem->head != nullptr) {
		Waiter* next = sem->head;
		if (next->word.load(std::memory_order_acquire) == kWoken && !next->queued)
			break;
		if (next->count > sem->netCount)
			break;
		sem->netCount -= next->count;
		Unlink(sem, next);
		Wake(next, sem->deleted.load(std::memory_order_relaxed)
			? B_BAD_SEM_ID : B_OK);
	}
}

struct CancelCtx {
	Semaphore* sem;
	Waiter* waiter;
};

void
CancelWaiter(void* arg)
{
	kanso::DisarmThreadBlock();
	auto* ctx = static_cast<CancelCtx*>(arg);
	SpinGuard lock(ctx->sem->mu);
	if (ctx->waiter->queued)
		RemoveFailedWaiter(ctx->sem, ctx->waiter);
}

void
LinkTail(Semaphore* sem, Waiter* waiter)
{
	waiter->next = nullptr;
	waiter->prev = sem->tail;
	if (sem->tail != nullptr)
		sem->tail->next = waiter;
	else
		sem->head = waiter;
	sem->tail = waiter;
	waiter->queued = true;
	sem->waiters.store(1, std::memory_order_release);
}

status_t
FinishQueuedWait(Semaphore* sem, Waiter& waiter, SpinGuard& lock,
	const kanso::Deadline& deadline, uint32 flags)
{
	bool isHead = sem->head == &waiter;
	CancelCtx ctx{sem, &waiter};
	lock.unlock();

	kanso::ArmThreadBlock(&waiter.word);
	status_t waitStatus = B_OK;
	int oldCancel = PTHREAD_CANCEL_ENABLE;
	pthread_cleanup_push(CancelWaiter, &ctx);
	if (isHead) {
		int32_t budget = sem->spinBudget.load(std::memory_order_relaxed);
		int32_t i = 0;
		while (i < budget
			&& waiter.word.load(std::memory_order_acquire) == kWaiting) {
			CpuRelax();
			if ((i & 63) == 63)
				sched_yield();
			i++;
		}
		int32_t next = i < budget
			? std::min<int32_t>(4000, budget + budget / 4 + 16)
			: std::max<int32_t>(128, budget / 2);
		sem->spinBudget.store(next, std::memory_order_relaxed);
	}
	for (;;) {
		int32_t word = waiter.word.load(std::memory_order_acquire);
		if (word == kWoken)
			break;
		if (word == kWaiting
			&& !waiter.word.compare_exchange_strong(word, kSleeping,
				std::memory_order_acq_rel)) {
			if (word == kWoken)
				break;
		}
		waitStatus = kanso::FutexWaitDeadline(&waiter.word, kSleeping, deadline,
			flags);
		if (waiter.word.load(std::memory_order_acquire) == kWoken)
			break;
		if (waitStatus == B_TIMED_OUT || waitStatus == B_WOULD_BLOCK
			|| waitStatus == B_INTERRUPTED) {
			break;
		}
	}
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &oldCancel);
	pthread_cleanup_pop(0);
	kanso::DisarmThreadBlock();

	lock.lock();
	status_t result;
	if (!waiter.queued) {
		result = waiter.status;
		if (result == B_OK)
			sem->latestHolder.store(kanso::CurrentTid(), std::memory_order_relaxed);
	} else {
		RemoveFailedWaiter(sem, &waiter);
		if (sem->deleted.load(std::memory_order_relaxed))
			result = B_BAD_SEM_ID;
		else if (waitStatus == B_INTERRUPTED || kanso::ThreadKillRequested())
			result = B_INTERRUPTED;
		else if (waitStatus == B_WOULD_BLOCK)
			result = B_WOULD_BLOCK;
		else
			result = B_TIMED_OUT;
	}
	lock.unlock();
	pthread_setcancelstate(oldCancel, nullptr);
	pthread_testcancel();
	return result;
}

bool
ConsumeGrant(Semaphore* sem)
{
	int32_t g = sem->grants.load(std::memory_order_acquire);
	while (g > 0) {
		if (sem->grants.compare_exchange_weak(g, g - 1,
				std::memory_order_acq_rel, std::memory_order_relaxed)) {
			return true;
		}
	}
	return false;
}

status_t
ParkWait(std::atomic<int32_t>* word, int32_t expected)
{
	if (word->load(std::memory_order_acquire) != expected)
		return B_OK;
	// Bounded so kill_thread is observed even when the cancel signal lands
	// before this wait (the signal does not interrupt a future futex). The
	// releaser still wakes the futex immediately.
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	ts.tv_nsec += 2000000;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec += 1;
		ts.tv_nsec -= 1000000000L;
	}
	int rc = kanso::FutexWaitValue(word, expected, &ts, CLOCK_MONOTONIC);
	if (rc == 0 || errno == EAGAIN || errno == EINTR || errno == ETIMEDOUT
		|| errno == EWOULDBLOCK) {
		return B_OK;
	}
	return B_FROM_POSIX_ERROR(errno);
}

status_t JoinFifoAlreadyCounted(Semaphore* sem);

// Wait until lock-free unit traffic has left, then move parked unit
// waiters onto the FIFO queue in front of the caller.
void
CloseAndMigrate(Semaphore* sem)
{
	// Store then load against the releaser's fetch_add then load: both
	// sides are seq_cst, or x86 may let each miss the other's store.
	sem->waiters.store(1, std::memory_order_seq_cst);
	while (sem->inflight.load(std::memory_order_seq_cst) != 0)
		CpuRelax();
	if (sem->parkers.load(std::memory_order_acquire) == 0)
		return;

	sem->migrating.store(1, std::memory_order_release);
	sem->parkWord.fetch_add(1, std::memory_order_release);
	kanso::FutexWake(&sem->parkWord, INT32_MAX);
	int spins = 0;
	while (sem->parkers.load(std::memory_order_acquire) != 0) {
		if ((++spins & 15) == 0) {
			kanso::FutexWake(&sem->parkWord, INT32_MAX);
			sched_yield();
		}
		CpuRelax();
	}
	sem->mu.Lock();
	if (sem->head != nullptr)
		sem->netCount = 0;
	sem->mu.Unlock();
	sem->migrating.store(0, std::memory_order_release);
}

// Take sem->mu with FIFO mode on and no lock-free traffic in flight.
// CloseAndMigrate runs before the lock, so an acquire that took the lock
// first may have turned FIFO mode off again (SlowAcquire success with an
// empty queue). A lock-free release_sem that then sees waiters == 0 adds
// its unit after this thread has counted itself and linked, grants it to
// parkers that do not exist, and the FIFO waiter sleeps with no holder.
// Close again under the lock; with no parkers left the count is stable
// until the lock is dropped. Returns false when the sem is gone.
bool
CloseLocked(Semaphore* sem)
{
	for (;;) {
		CloseAndMigrate(sem);
		if (!LockLive(sem->id, &sem))
			return false;
		sem->waiters.store(1, std::memory_order_seq_cst);
		while (sem->inflight.load(std::memory_order_seq_cst) != 0)
			CpuRelax();
		if (sem->parkers.load(std::memory_order_acquire) == 0)
			return true;
		sem->mu.Unlock();
	}
}

status_t
JoinFifoAlreadyCounted(Semaphore* sem)
{
	// count already includes our -1. Link and wait with the FIFO protocol
	// so a later B_RELEASE_ALL / delete / larger request sees us in order.
	// Do not wait on `migrating` here: the closer is waiting for parkers
	// to drop, and this thread is one of those parkers.
	if (!LockLive(sem->id, &sem)) {
		sem->parkers.fetch_sub(1, std::memory_order_acq_rel);
		return B_BAD_SEM_ID;
	}
	SpinGuard lock(sem->mu, true);
	Waiter waiter;
	waiter.count = 1;
	LinkTail(sem, &waiter);
	sem->parkers.fetch_sub(1, std::memory_order_acq_rel);
	kanso::Deadline forever;
	return FinishQueuedWait(sem, waiter, lock, forever, 0);
}

status_t
Park(Semaphore* sem, int32_t seenGen)
{
	// kill_thread stores into this word and wakes it. The grant futex is a
	// different address, so a kill that arrives before the wait would not
	// interrupt it. Poll the word; ParkWait also returns every couple of
	// milliseconds.
	std::atomic<int32_t> killWord{0};
	kanso::ArmThreadBlock(&killWord);
	for (;;) {
		if (killWord.load(std::memory_order_acquire) == kWoken
			|| kanso::ThreadKillRequested()) {
			kanso::DisarmThreadBlock();
			sem->count.fetch_add(1, std::memory_order_acq_rel);
			sem->parkers.fetch_sub(1, std::memory_order_acq_rel);
			return B_INTERRUPTED;
		}
		if (sem->specialGen.load(std::memory_order_acquire) != seenGen) {
			kanso::DisarmThreadBlock();
			sem->count.fetch_add(1, std::memory_order_acq_rel);
			sem->parkers.fetch_sub(1, std::memory_order_acq_rel);
			return sem->specialStatus.load(std::memory_order_acquire);
		}
		if (ConsumeGrant(sem)) {
			kanso::DisarmThreadBlock();
			sem->parkers.fetch_sub(1, std::memory_order_acq_rel);
			sem->latestHolder.store(kanso::CurrentTid(), std::memory_order_relaxed);
			return B_OK;
		}
		if (sem->deleted.load(std::memory_order_acquire)) {
			kanso::DisarmThreadBlock();
			sem->parkers.fetch_sub(1, std::memory_order_acq_rel);
			return B_BAD_SEM_ID;
		}
		if (sem->waiters.load(std::memory_order_acquire) != 0) {
			kanso::DisarmThreadBlock();
			return JoinFifoAlreadyCounted(sem);
		}

		int32_t seen = sem->parkWord.load(std::memory_order_acquire);
		if (sem->specialGen.load(std::memory_order_acquire) != seenGen)
			continue;
		if (sem->grants.load(std::memory_order_acquire) > 0)
			continue;
		if (sem->deleted.load(std::memory_order_acquire))
			continue;
		if (kanso::ThreadKillRequested())
			continue;
		if (sem->waiters.load(std::memory_order_acquire) != 0)
			continue;
		ParkWait(&sem->parkWord, seen);
	}
}

void
TookUnit(Semaphore* sem)
{
	sem->latestHolder.store(kanso::CurrentTid(), std::memory_order_relaxed);
}

status_t
FastAcquire(Semaphore* sem, bool* goSlow)
{
	*goSlow = false;
	sem->inflight.fetch_add(1, std::memory_order_seq_cst);

	if (sem->deleted.load(std::memory_order_acquire)) {
		sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
		return B_BAD_SEM_ID;
	}
	if (sem->waiters.load(std::memory_order_seq_cst) != 0) {
		sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
		*goSlow = true;
		return B_OK;
	}

	int32_t seenGen = sem->specialGen.load(std::memory_order_acquire);
	bool spinning = false;

	for (int i = 0; i < kUnitSpin; i++) {
		int32_t available = sem->count.load(std::memory_order_relaxed);
		if (available > 0
			&& sem->count.compare_exchange_weak(available, available - 1,
				std::memory_order_acq_rel, std::memory_order_relaxed)) {
			if (sem->deleted.load(std::memory_order_acquire)) {
				sem->count.fetch_add(1, std::memory_order_acq_rel);
				if (spinning)
					sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
				sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
				return B_BAD_SEM_ID;
			}
			if (spinning)
				sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
			TookUnit(sem);
			sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
			return B_OK;
		}
		// A zero count has to show up in get_sem_count before this thread
		// sleeps. Publish on the first look, then keep trying the CAS so a
		// releaser that is already running does not turn into a futex.
		if (!spinning && available <= 0) {
			sem->spinners.fetch_add(1, std::memory_order_acq_rel);
			spinning = true;
		}
		if ((i & 63) == 0) {
			if (sem->waiters.load(std::memory_order_acquire) != 0) {
				if (spinning)
					sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
				sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
				*goSlow = true;
				return B_OK;
			}
			if (sem->deleted.load(std::memory_order_acquire)) {
				if (spinning)
					sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
				sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
				return B_BAD_SEM_ID;
			}
			if (sem->specialGen.load(std::memory_order_acquire) != seenGen) {
				if (spinning)
					sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
				sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
				return sem->specialStatus.load(std::memory_order_acquire);
			}
			if (kanso::ThreadKillRequested()) {
				if (spinning)
					sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
				sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
				return B_INTERRUPTED;
			}
		}
		CpuRelax();
		if (i >= 128 && (i & 255) == 0)
			sched_yield();
	}

	if (sem->waiters.load(std::memory_order_acquire) != 0
		|| sem->deleted.load(std::memory_order_acquire)) {
		if (spinning)
			sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
		sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
		if (sem->deleted.load(std::memory_order_acquire))
			return B_BAD_SEM_ID;
		*goSlow = true;
		return B_OK;
	}

	// Commit the negative count, then drop the spinner bit so get_sem_count
	// does not count this thread twice.
	int32_t prev = sem->count.fetch_sub(1, std::memory_order_acq_rel);
	if (spinning)
		sem->spinners.fetch_sub(1, std::memory_order_acq_rel);
	if (prev > 0) {
		TookUnit(sem);
		sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
		return B_OK;
	}
	if (sem->waiters.load(std::memory_order_acquire) != 0
		|| sem->deleted.load(std::memory_order_acquire)) {
		sem->count.fetch_add(1, std::memory_order_acq_rel);
		sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
		if (sem->deleted.load(std::memory_order_acquire))
			return B_BAD_SEM_ID;
		*goSlow = true;
		return B_OK;
	}

	sem->parkers.fetch_add(1, std::memory_order_acq_rel);
	sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
	return Park(sem, seenGen);
}

status_t
SlowAcquire(Semaphore* sem, int32 count, uint32 flags, bigtime_t timeout)
{
	kanso::Deadline deadline = kanso::MakeDeadline(flags, timeout);

	if (deadline.IsPoll() || (!deadline.IsInfinite() && deadline.Expired())) {
		if (!LockLive(sem->id, &sem))
			return B_BAD_SEM_ID;
		SpinGuard lock(sem->mu, true);
		if (sem->head == nullptr)
			sem->netCount = sem->count.load(std::memory_order_relaxed);
		if (sem->count.load(std::memory_order_relaxed) < count) {
			if (deadline.IsPoll())
				return B_WOULD_BLOCK;
			return B_TIMED_OUT;
		}
		sem->count.fetch_sub(count, std::memory_order_relaxed);
		sem->netCount -= count;
		TookUnit(sem);
		if (sem->head == nullptr)
			sem->waiters.store(0, std::memory_order_release);
		return B_OK;
	}

	if (!CloseLocked(sem))
		return B_BAD_SEM_ID;
	SpinGuard lock(sem->mu, true);
	if (sem->head == nullptr)
		sem->netCount = sem->count.load(std::memory_order_relaxed);

	sem->count.fetch_sub(count, std::memory_order_relaxed);
	if (sem->count.load(std::memory_order_relaxed) >= 0) {
		sem->netCount -= count;
		TookUnit(sem);
		if (sem->head == nullptr)
			sem->waiters.store(0, std::memory_order_release);
		return B_OK;
	}

	Waiter waiter;
	waiter.count = count;
	LinkTail(sem, &waiter);
	return FinishQueuedWait(sem, waiter, lock, deadline, flags);
}

status_t AcquireBody(sem_id id, int32 count, uint32 flags,
	bigtime_t timeout);

// A killed thread does not return to its own code (Haiku kill_thread).
// The wait ends with B_INTERRUPTED once the kill is seen; pthread_cancel
// is deferred and would let the caller run on, take another lock and be
// cancelled holding it. End the thread here instead.
status_t
AcquireEtc(sem_id id, int32 count, uint32 flags, bigtime_t timeout)
{
	status_t status = AcquireBody(id, count, flags, timeout);
	if (status == B_INTERRUPTED && kanso::ThreadKillRequested())
		exit_thread(B_INTERRUPTED);
	return status;
}

status_t
AcquireBody(sem_id id, int32 count, uint32 flags, bigtime_t timeout)
{
	if (id < 0)
		return B_BAD_SEM_ID;
	if (count <= 0
		|| ((flags & B_RELATIVE_TIMEOUT) != 0
			&& (flags & B_ABSOLUTE_TIMEOUT) != 0)) {
		return B_BAD_VALUE;
	}

	Semaphore* sem = PinSemaphore(id);
	if (sem == nullptr)
		return B_BAD_SEM_ID;

	const bool unit = count == 1
		&& (flags & (B_RELATIVE_TIMEOUT | B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT)) == 0;
	if (unit) {
		bool goSlow = false;
		status_t status = FastAcquire(sem, &goSlow);
		if (!goSlow)
			return status;
		if (sem->deleted.load(std::memory_order_acquire))
			return B_BAD_SEM_ID;
	}
	return SlowAcquire(sem, count, flags, timeout);
}

void
GrantParkers(Semaphore* sem, int32_t prev, int32_t added)
{
	if (prev >= 0 || added <= 0)
		return;
	int32_t owe = -prev;
	int32_t give = added < owe ? added : owe;
	sem->grants.fetch_add(give, std::memory_order_acq_rel);
	sem->parkWord.fetch_add(1, std::memory_order_release);
	kanso::FutexWake(&sem->parkWord, give);
}

status_t ReleaseSlow(Semaphore* sem, int32 count, uint32 flags);

status_t
ReleaseFlagged(Semaphore* sem, int32 count, uint32 flags)
{
	if ((flags & B_RELEASE_ALL) != 0) {
		if (sem->spinners.load(std::memory_order_acquire) == 0
			&& sem->parkers.load(std::memory_order_acquire) == 0
			&& sem->waiters.load(std::memory_order_acquire) == 0) {
			return B_OK;
		}
		int32_t unblock = count < 0 ? count : B_OK;
		sem->specialStatus.store(unblock, std::memory_order_relaxed);
		sem->grants.store(0, std::memory_order_relaxed);
		sem->specialGen.fetch_add(1, std::memory_order_release);
		sem->parkWord.fetch_add(1, std::memory_order_release);
		kanso::FutexWake(&sem->parkWord, INT32_MAX);
		int spins = 0;
		while (sem->spinners.load(std::memory_order_acquire) != 0
			|| sem->parkers.load(std::memory_order_acquire) != 0) {
			if ((++spins & 15) == 0) {
				kanso::FutexWake(&sem->parkWord, INT32_MAX);
				sched_yield();
			}
			CpuRelax();
		}
		if (sem->waiters.load(std::memory_order_acquire) != 0)
			return ReleaseSlow(sem, count, flags);
		return B_OK;
	}

	// B_RELEASE_IF_WAITING_ONLY: satisfy current unit waiters and keep none
	// of the surplus. FIFO waiters go through the locked path.
	if (sem->waiters.load(std::memory_order_acquire) != 0)
		return ReleaseSlow(sem, count, flags);

	int32_t parked = sem->parkers.load(std::memory_order_acquire);
	int32_t spinning = sem->spinners.load(std::memory_order_acquire);
	int32_t waiting = parked + spinning;
	if (waiting <= 0)
		return B_OK;
	int32_t give = count < waiting ? count : waiting;
	if (give <= 0)
		return B_OK;
	sem->count.fetch_add(give, std::memory_order_release);
	if (parked > 0) {
		int32_t gp = give < parked ? give : parked;
		sem->grants.fetch_add(gp, std::memory_order_acq_rel);
		sem->parkWord.fetch_add(1, std::memory_order_release);
		kanso::FutexWake(&sem->parkWord, gp);
	}
	return B_OK;
}

status_t
ReleaseSlow(Semaphore* sem, int32 count, uint32 flags)
{
	while (sem->migrating.load(std::memory_order_acquire) != 0)
		CpuRelax();
	if (!LockLive(sem->id, &sem))
		return B_BAD_SEM_ID;
	SpinGuard lock(sem->mu, true);
	if (sem->head == nullptr)
		sem->netCount = sem->count.load(std::memory_order_relaxed);

	status_t unblockStatus = B_OK;
	if ((flags & B_RELEASE_ALL) != 0) {
		if (count < 0)
			unblockStatus = count;
		count = sem->netCount - sem->count.load(std::memory_order_relaxed);
		if (count == 0)
			return B_OK;
		flags |= B_RELEASE_IF_WAITING_ONLY;
	}

	while (count > 0) {
		Waiter* entry = sem->head;
		if (entry == nullptr) {
			if ((flags & B_RELEASE_IF_WAITING_ONLY) == 0) {
				sem->count.fetch_add(count, std::memory_order_relaxed);
				sem->netCount += count;
			}
			break;
		}
		if (entry->count > sem->netCount + count) {
			sem->count.fetch_add(count, std::memory_order_relaxed);
			sem->netCount += count;
			break;
		}
		int32 delta = std::min(count, entry->count);
		sem->count.fetch_add(delta, std::memory_order_relaxed);
		sem->netCount += delta - entry->count;
		count -= delta;
		Unlink(sem, entry);
		Wake(entry, unblockStatus);
	}
	return B_OK;
}

}  // namespace sem_detail

using namespace sem_detail;

sem_id
create_sem(int32 count, const char* name)
{
	if (count < 0)
		return B_BAD_VALUE;

	auto sem = std::make_shared<Semaphore>();
	sem->count.store(count, std::memory_order_relaxed);
	sem->netCount = count;
	sem->team = kanso::Team();
	if (name == nullptr || name[0] == '\0')
		name = "unnamed semaphore";
	sem->name.assign(name, strnlen(name, B_OS_NAME_LENGTH - 1));

	sem_id id = Sems().Add(sem);
	if (id < 0)
		return B_NO_MORE_SEMS;
	sem->id = id;
	return id;
}

status_t
delete_sem(sem_id id)
{
	auto sem = Sems().Remove(id);
	if (!sem)
		return B_BAD_SEM_ID;

	sem->deleted.store(true, std::memory_order_release);
	sem->specialStatus.store(B_BAD_SEM_ID, std::memory_order_relaxed);
	sem->specialGen.fetch_add(1, std::memory_order_release);
	sem->parkWord.fetch_add(1, std::memory_order_release);
	kanso::FutexWake(&sem->parkWord, INT32_MAX);

	SpinGuard lock(sem->mu);
	while (sem->head != nullptr) {
		Waiter* waiter = sem->head;
		Unlink(sem.get(), waiter);
		Wake(waiter, B_BAD_SEM_ID);
	}
	return B_OK;
}

status_t
acquire_sem(sem_id id)
{
	return acquire_sem_etc(id, 1, 0, 0);
}

status_t
acquire_sem_etc(sem_id id, int32 count, uint32 flags, bigtime_t timeout)
{
	return AcquireEtc(id, count, flags, timeout);
}

status_t
release_sem(sem_id id)
{
	return release_sem_etc(id, 1, 0);
}

status_t
release_sem_etc(sem_id id, int32 count, uint32 flags)
{
	if (id < 0)
		return B_BAD_SEM_ID;
	if (count <= 0 && (flags & B_RELEASE_ALL) == 0)
		return B_BAD_VALUE;

	Semaphore* sem = PinSemaphore(id);
	if (sem == nullptr || sem->deleted.load(std::memory_order_acquire))
		return B_BAD_SEM_ID;

	if ((flags & (B_RELEASE_ALL | B_RELEASE_IF_WAITING_ONLY)) != 0)
		return ReleaseFlagged(sem, count, flags);

	sem->inflight.fetch_add(1, std::memory_order_seq_cst);
	if (sem->waiters.load(std::memory_order_seq_cst) == 0
		&& !sem->deleted.load(std::memory_order_acquire)) {
		int32_t prev = sem->count.fetch_add(count, std::memory_order_release);
		GrantParkers(sem, prev, count);
		sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
		return B_OK;
	}
	sem->inflight.fetch_sub(1, std::memory_order_acq_rel);
	return ReleaseSlow(sem, count, flags);
}

status_t
get_sem_count(sem_id id, int32* threadCount)
{
	if (threadCount == nullptr)
		return B_BAD_VALUE;
	if (id < 0)
		return B_BAD_SEM_ID;
	Semaphore* sem = nullptr;
	if (!LockLive(id, &sem))
		return B_BAD_SEM_ID;
	SpinGuard lock(sem->mu, true);
	int32_t count = sem->count.load(std::memory_order_relaxed);
	int32_t spinning = sem->spinners.load(std::memory_order_relaxed);
	*threadCount = count - spinning;
	return B_OK;
}

status_t
_get_sem_info(sem_id id, sem_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(sem_info))
		return B_BAD_VALUE;
	if (id < 0)
		return B_BAD_SEM_ID;
	Semaphore* sem = nullptr;
	if (!LockLive(id, &sem))
		return B_BAD_SEM_ID;
	SpinGuard lock(sem->mu, true);
	memset(info, 0, sizeof(*info));
	info->sem = id;
	info->team = sem->team;
	snprintf(info->name, sizeof(info->name), "%s", sem->name.c_str());
	info->count = sem->count.load(std::memory_order_relaxed);
	info->latest_holder = sem->latestHolder.load(std::memory_order_relaxed);
	return B_OK;
}

status_t
_get_next_sem_info(team_id team, int32* cookie, sem_info* info, size_t size)
{
	if (cookie == nullptr || info == nullptr || size != sizeof(sem_info))
		return B_BAD_VALUE;
	if (team < 0)
		return B_BAD_TEAM_ID;

	team_id self = kanso::Team();
	if (team != B_CURRENT_TEAM && team != self) {
		std::string path = "/proc/" + std::to_string(team);
		if (access(path.c_str(), F_OK) != 0)
			return B_BAD_TEAM_ID;
		return B_BAD_VALUE;
	}

	int32 seen = *cookie;
	auto sem = Sems().NextAfter(&seen);
	if (!sem)
		return B_BAD_VALUE;
	*cookie = seen;
	return _get_sem_info(sem->id, info, size);
}
