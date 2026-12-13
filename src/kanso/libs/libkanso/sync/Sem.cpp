// Kanso semaphores on a mutex + per-waiter futex. Counting matches kernel
// sem.cpp: FIFO, a large request at the head blocks smaller ones behind it,
// and get_sem_count goes negative by the outstanding request total.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "core/CurrentTid.h"
#include "thread/team.h"
#include "core/IdTable.h"
#include "thread/Futex.h"

#include <OS.h>

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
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

// The head waiter spins before it sleeps: under light contention the
// releaser hands the units over within a few microseconds, while sleeping and
// waking costs two context switches. The budget adapts per semaphore (like
// glibc's adaptive mutex): it grows when spins catch the handoff and shrinks
// when they don't, so oversubscribed contention doesn't burn the releaser's CPU.
constexpr int32_t kSpinMin = 50;
constexpr int32_t kSpinMax = 4000;
constexpr int32_t kSpinStart = 2000;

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

struct Semaphore {
	std::mutex mu;
	int32 count = 0;
	int32 netCount = 0;
	std::string name;
	thread_id latestHolder = 0;
	team_id team = 0;
	sem_id id = -1;
	bool deleted = false;
	Waiter* head = nullptr;
	Waiter* tail = nullptr;
	std::atomic<int32_t> spinBudget{kSpinStart};
};

kanso::IdTable<Semaphore>&
Sems()
{
	static kanso::IdTable<Semaphore> table;
	return table;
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
}

void
Wake(Waiter* waiter, status_t status)
{
	waiter->status = status;
	// Called with sem->mu held; the waiter re-locks it before returning, so
	// its stack frame is still alive here.
	if (waiter->word.exchange(kWoken, std::memory_order_acq_rel) == kSleeping)
		kanso::FutexWake(&waiter->word, 1);
}

// Failed waiter left the queue. Refund its request and wake the new head
// when net_count already covers it (kernel remove_thread_from_sem).
void
RemoveFailedWaiter(Semaphore* sem, Waiter* waiter)
{
	if (!waiter->queued)
		return;
	Unlink(sem, waiter);
	sem->count += waiter->count;

	while (sem->head != nullptr) {
		Waiter* next = sem->head;
		if (next->word.load(std::memory_order_acquire) == kWoken && !next->queued)
			break;
		if (next->count > sem->netCount)
			break;
		sem->netCount -= next->count;
		Unlink(sem, next);
		Wake(next, sem->deleted ? B_BAD_SEM_ID : B_OK);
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
	std::lock_guard<std::mutex> lock(ctx->sem->mu);
	if (ctx->waiter->queued)
		RemoveFailedWaiter(ctx->sem, ctx->waiter);
}

status_t
AcquireEtc(sem_id id, int32 count, uint32 flags, bigtime_t timeout)
{
	if (id < 0)
		return B_BAD_SEM_ID;
	if (count <= 0
		|| ((flags & B_RELATIVE_TIMEOUT) != 0
			&& (flags & B_ABSOLUTE_TIMEOUT) != 0)) {
		return B_BAD_VALUE;
	}

	auto sem = Sems().Lookup(id);
	if (!sem)
		return B_BAD_SEM_ID;

	kanso::Deadline deadline = kanso::MakeDeadline(flags, timeout);

	std::unique_lock<std::mutex> lock(sem->mu);
	if (sem->deleted)
		return B_BAD_SEM_ID;

	if (sem->count - count < 0) {
		if (deadline.IsPoll())
			return B_WOULD_BLOCK;
		// Absolute timeout already in the past, including a negative one:
		// try once (the check above) then time out. Relative zero is poll.
		if (!deadline.IsInfinite() && deadline.Expired())
			return B_TIMED_OUT;
	}

	sem->count -= count;
	if (sem->count >= 0) {
		sem->netCount -= count;
		sem->latestHolder = kanso::CurrentTid();
		return B_OK;
	}

	Waiter waiter;
	waiter.count = count;
	waiter.next = nullptr;
	waiter.prev = sem->tail;
	if (sem->tail != nullptr)
		sem->tail->next = &waiter;
	else
		sem->head = &waiter;
	sem->tail = &waiter;
	waiter.queued = true;
	bool isHead = sem->head == &waiter;

	CancelCtx ctx{sem.get(), &waiter};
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
			i++;
		}
		int32_t next = i < budget ? std::min(kSpinMax, budget + budget / 4 + 16)
			: std::max(kSpinMin, budget / 2);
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
			sem->latestHolder = kanso::CurrentTid();
	} else {
		RemoveFailedWaiter(sem.get(), &waiter);
		if (sem->deleted)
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

}  // namespace sem_detail

using namespace sem_detail;

sem_id
create_sem(int32 count, const char* name)
{
	if (count < 0)
		return B_BAD_VALUE;

	auto sem = std::make_shared<Semaphore>();
	sem->count = count;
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

	std::lock_guard<std::mutex> lock(sem->mu);
	sem->deleted = true;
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
	// B_DO_NOT_RESCHEDULE is advisory on Linux; the wake still happens.
	if (id < 0)
		return B_BAD_SEM_ID;
	if (count <= 0 && (flags & B_RELEASE_ALL) == 0)
		return B_BAD_VALUE;

	auto sem = Sems().Lookup(id);
	if (!sem)
		return B_BAD_SEM_ID;

	std::lock_guard<std::mutex> lock(sem->mu);
	if (sem->deleted)
		return B_BAD_SEM_ID;

	status_t unblockStatus = B_OK;
	if ((flags & B_RELEASE_ALL) != 0) {
		if (count < 0)
			unblockStatus = count;
		count = sem->netCount - sem->count;
		if (count == 0)
			return B_OK;
		flags |= B_RELEASE_IF_WAITING_ONLY;
	}

	while (count > 0) {
		Waiter* entry = sem->head;
		if (entry == nullptr) {
			if ((flags & B_RELEASE_IF_WAITING_ONLY) == 0) {
				sem->count += count;
				sem->netCount += count;
			}
			break;
		}
		if (entry->count > sem->netCount + count) {
			sem->count += count;
			sem->netCount += count;
			break;
		}
		int32 delta = std::min(count, entry->count);
		sem->count += delta;
		sem->netCount += delta - entry->count;
		count -= delta;
		Unlink(sem.get(), entry);
		Wake(entry, unblockStatus);
	}
	return B_OK;
}

status_t
get_sem_count(sem_id id, int32* threadCount)
{
	if (threadCount == nullptr)
		return B_BAD_VALUE;
	if (id < 0)
		return B_BAD_SEM_ID;
	auto sem = Sems().Lookup(id);
	if (!sem)
		return B_BAD_SEM_ID;
	std::lock_guard<std::mutex> lock(sem->mu);
	if (sem->deleted)
		return B_BAD_SEM_ID;
	*threadCount = sem->count;
	return B_OK;
}

status_t
_get_sem_info(sem_id id, sem_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(sem_info))
		return B_BAD_VALUE;
	if (id < 0)
		return B_BAD_SEM_ID;
	auto sem = Sems().Lookup(id);
	if (!sem)
		return B_BAD_SEM_ID;
	std::lock_guard<std::mutex> lock(sem->mu);
	if (sem->deleted)
		return B_BAD_SEM_ID;
	memset(info, 0, sizeof(*info));
	info->sem = id;
	info->team = sem->team;
	snprintf(info->name, sizeof(info->name), "%s", sem->name.c_str());
	info->count = sem->count;
	info->latest_holder = sem->latestHolder;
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
