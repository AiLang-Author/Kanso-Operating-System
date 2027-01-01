/* Stand-ins for what libkanso provides, for the test library that does not
   link it. KitPlaceholders.cpp has the symbols of other kits. */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <OS.h>
#include <SupportDefs.h>

extern "C" {

int __libc_argc = 0;
char** __libc_argv = nullptr;

/* glibc passes (argc, argv, envp) to a shared library's .init_array. */
__attribute__((section(".init_array"), used))
void (*const kanso_capture_args)(int, char**, char**) =
	[](int argc, char** argv, char**) {
		__libc_argc = argc;
		__libc_argv = argv;
	};

mode_t __gUmask = 022;

}

/* BLocker constructs a semaphore from its constructor. The real semaphore
   implementation belongs to another lane. This is only so the test library
   can load and so a contended BLocker waits instead of racing. */
namespace {

struct Sem {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	int32 count;
	bool live;
};

constexpr int kMaxSems = 256;
Sem gSems[kMaxSems];
pthread_mutex_t gSemLock = PTHREAD_MUTEX_INITIALIZER;
int gNextSem = 0;

struct ThreadSlot {
	pthread_t thread;
	thread_id id;
	bool used;
};

constexpr int kMaxThreads = 128;
ThreadSlot gThreads[kMaxThreads];
pthread_mutex_t gThreadLock = PTHREAD_MUTEX_INITIALIZER;
thread_id gNextThread = 1;

Sem*
LookupSem(sem_id id)
{
	if (id <= 0 || id > gNextSem)
		return NULL;
	Sem* sem = &gSems[id - 1];
	if (!sem->live)
		return NULL;
	return sem;
}

void
AbsTimeout(bigtime_t timeout, struct timespec* abs)
{
	clock_gettime(CLOCK_REALTIME, abs);
	abs->tv_sec += timeout / 1000000;
	abs->tv_nsec += (timeout % 1000000) * 1000;
	if (abs->tv_nsec >= 1000000000L) {
		abs->tv_sec += 1;
		abs->tv_nsec -= 1000000000L;
	}
}

} // namespace

extern "C" sem_id
create_sem(int32 count, const char* /*name*/)
{
	pthread_mutex_lock(&gSemLock);
	if (gNextSem >= kMaxSems) {
		pthread_mutex_unlock(&gSemLock);
		return B_NO_MORE_SEMS;
	}
	int index = gNextSem++;
	pthread_mutex_unlock(&gSemLock);

	Sem* sem = &gSems[index];
	pthread_mutex_init(&sem->mu, NULL);
	pthread_cond_init(&sem->cv, NULL);
	sem->count = count;
	sem->live = true;
	return index + 1;
}

extern "C" status_t
delete_sem(sem_id id)
{
	pthread_mutex_lock(&gSemLock);
	Sem* sem = LookupSem(id);
	if (sem == NULL) {
		pthread_mutex_unlock(&gSemLock);
		return B_BAD_SEM_ID;
	}
	pthread_mutex_lock(&sem->mu);
	sem->live = false;
	pthread_cond_broadcast(&sem->cv);
	pthread_mutex_unlock(&sem->mu);
	pthread_mutex_unlock(&gSemLock);
	return B_OK;
}

extern "C" status_t
acquire_sem_etc(sem_id id, int32 count, uint32 flags, bigtime_t timeout)
{
	if (count <= 0)
		return B_BAD_VALUE;
	pthread_mutex_lock(&gSemLock);
	Sem* sem = LookupSem(id);
	pthread_mutex_unlock(&gSemLock);
	if (sem == NULL)
		return B_BAD_SEM_ID;

	bool infinite = (flags & B_RELATIVE_TIMEOUT) == 0
		|| timeout >= (B_INFINITE_TIMEOUT / 2);
	struct timespec abs;
	if (!infinite && (flags & B_RELATIVE_TIMEOUT) != 0)
		AbsTimeout(timeout, &abs);

	pthread_mutex_lock(&sem->mu);
	while (sem->live && sem->count < count) {
		if (infinite) {
			pthread_cond_wait(&sem->cv, &sem->mu);
			continue;
		}
		if (timeout == 0) {
			pthread_mutex_unlock(&sem->mu);
			return B_WOULD_BLOCK;
		}
		int waited = pthread_cond_timedwait(&sem->cv, &sem->mu, &abs);
		if (waited == ETIMEDOUT) {
			pthread_mutex_unlock(&sem->mu);
			return B_TIMED_OUT;
		}
	}
	if (!sem->live) {
		pthread_mutex_unlock(&sem->mu);
		return B_BAD_SEM_ID;
	}
	sem->count -= count;
	pthread_mutex_unlock(&sem->mu);
	return B_OK;
}

extern "C" status_t
acquire_sem(sem_id id)
{
	return acquire_sem_etc(id, 1, 0, B_INFINITE_TIMEOUT);
}

extern "C" status_t
release_sem_etc(sem_id id, int32 count, uint32 /*flags*/)
{
	if (count <= 0)
		return B_BAD_VALUE;
	pthread_mutex_lock(&gSemLock);
	Sem* sem = LookupSem(id);
	pthread_mutex_unlock(&gSemLock);
	if (sem == NULL)
		return B_BAD_SEM_ID;
	pthread_mutex_lock(&sem->mu);
	sem->count += count;
	pthread_cond_broadcast(&sem->cv);
	pthread_mutex_unlock(&sem->mu);
	return B_OK;
}

extern "C" status_t
release_sem(sem_id id)
{
	return release_sem_etc(id, 1, 0);
}

extern "C" thread_id
find_thread(const char* name)
{
	if (name != NULL)
		return B_NAME_NOT_FOUND;
	pthread_t self = pthread_self();
	pthread_mutex_lock(&gThreadLock);
	for (int i = 0; i < kMaxThreads; i++) {
		if (gThreads[i].used && pthread_equal(gThreads[i].thread, self)) {
			thread_id id = gThreads[i].id;
			pthread_mutex_unlock(&gThreadLock);
			return id;
		}
	}
	thread_id id = B_NO_MORE_THREADS;
	for (int i = 0; i < kMaxThreads; i++) {
		if (!gThreads[i].used) {
			gThreads[i].used = true;
			gThreads[i].thread = self;
			gThreads[i].id = gNextThread++;
			id = gThreads[i].id;
			break;
		}
	}
	pthread_mutex_unlock(&gThreadLock);
	return id;
}

/* Same story for the kernel mutex and rwlock helpers. A global constructor
   calls __rw_lock_init. The table is keyed by the caller's lock object. */
namespace {

struct HeldMutex {
	void* key;
	pthread_mutex_t mu;
	int recursion;
	bool used;
	bool recursive;
};

constexpr int kMaxHeld = 512;
HeldMutex gHeld[kMaxHeld];
pthread_mutex_t gHeldLock = PTHREAD_MUTEX_INITIALIZER;

HeldMutex*
FindHeld(void* key, bool recursive, bool create)
{
	pthread_mutex_lock(&gHeldLock);
	HeldMutex* slot = NULL;
	for (int i = 0; i < kMaxHeld; i++) {
		if (gHeld[i].used && gHeld[i].key == key) {
			slot = &gHeld[i];
			break;
		}
		if (slot == NULL && !gHeld[i].used)
			slot = &gHeld[i];
	}
	if (slot != NULL && !slot->used && create) {
		pthread_mutexattr_t attr;
		pthread_mutexattr_init(&attr);
		if (recursive)
			pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
		pthread_mutex_init(&slot->mu, &attr);
		pthread_mutexattr_destroy(&attr);
		slot->key = key;
		slot->recursion = 0;
		slot->recursive = recursive;
		slot->used = true;
	} else if (slot != NULL && !slot->used) {
		slot = NULL;
	}
	pthread_mutex_unlock(&gHeldLock);
	return slot;
}

struct HeldRw {
	void* key;
	pthread_rwlock_t rw;
	bool used;
};

constexpr int kMaxRw = 256;
HeldRw gRw[kMaxRw];
pthread_mutex_t gRwLock = PTHREAD_MUTEX_INITIALIZER;

HeldRw*
FindRw(void* key, bool create)
{
	pthread_mutex_lock(&gRwLock);
	HeldRw* slot = NULL;
	for (int i = 0; i < kMaxRw; i++) {
		if (gRw[i].used && gRw[i].key == key) {
			slot = &gRw[i];
			break;
		}
		if (slot == NULL && !gRw[i].used)
			slot = &gRw[i];
	}
	if (slot != NULL && !slot->used && create) {
		pthread_rwlock_init(&slot->rw, NULL);
		slot->key = key;
		slot->used = true;
	} else if (slot != NULL && !slot->used) {
		slot = NULL;
	}
	pthread_mutex_unlock(&gRwLock);
	return slot;
}

} // namespace

extern "C" void
__mutex_init(void* lock, const char* /*name*/)
{
	FindHeld(lock, false, true);
}

extern "C" void
__mutex_init_etc(void* lock, const char* name, uint32 /*flags*/)
{
	__mutex_init(lock, name);
}

extern "C" void
__mutex_destroy(void* lock)
{
	HeldMutex* slot = FindHeld(lock, false, false);
	if (slot == NULL)
		return;
	pthread_mutex_lock(&gHeldLock);
	slot->used = false;
	slot->key = NULL;
	pthread_mutex_unlock(&gHeldLock);
	pthread_mutex_destroy(&slot->mu);
}

extern "C" status_t
__mutex_lock(void* lock)
{
	HeldMutex* slot = FindHeld(lock, false, true);
	if (slot == NULL)
		return B_NO_MEMORY;
	pthread_mutex_lock(&slot->mu);
	return B_OK;
}

extern "C" void
__mutex_unlock(void* lock)
{
	HeldMutex* slot = FindHeld(lock, false, false);
	if (slot != NULL)
		pthread_mutex_unlock(&slot->mu);
}

extern "C" void
__rw_lock_init(void* lock, const char* /*name*/)
{
	FindRw(lock, true);
}

extern "C" void
__rw_lock_init_etc(void* lock, const char* name, uint32 /*flags*/)
{
	__rw_lock_init(lock, name);
}

extern "C" void
__rw_lock_destroy(void* lock)
{
	HeldRw* slot = FindRw(lock, false);
	if (slot == NULL)
		return;
	pthread_mutex_lock(&gRwLock);
	slot->used = false;
	slot->key = NULL;
	pthread_mutex_unlock(&gRwLock);
	pthread_rwlock_destroy(&slot->rw);
}

extern "C" status_t
__rw_lock_read_lock(void* lock)
{
	HeldRw* slot = FindRw(lock, true);
	if (slot == NULL)
		return B_NO_MEMORY;
	pthread_rwlock_rdlock(&slot->rw);
	return B_OK;
}

extern "C" status_t
__rw_lock_read_unlock(void* lock)
{
	HeldRw* slot = FindRw(lock, false);
	if (slot != NULL)
		pthread_rwlock_unlock(&slot->rw);
	return B_OK;
}

extern "C" status_t
__rw_lock_write_lock(void* lock)
{
	HeldRw* slot = FindRw(lock, true);
	if (slot == NULL)
		return B_NO_MEMORY;
	pthread_rwlock_wrlock(&slot->rw);
	return B_OK;
}

extern "C" status_t
__rw_lock_write_unlock(void* lock)
{
	HeldRw* slot = FindRw(lock, false);
	if (slot != NULL)
		pthread_rwlock_unlock(&slot->rw);
	return B_OK;
}

extern "C" void
__recursive_lock_init(void* lock, const char* /*name*/)
{
	FindHeld(lock, true, true);
}

extern "C" void
__recursive_lock_init_etc(void* lock, const char* name, uint32 /*flags*/)
{
	__recursive_lock_init(lock, name);
}

extern "C" void
__recursive_lock_destroy(void* lock)
{
	__mutex_destroy(lock);
}

extern "C" status_t
__recursive_lock_lock(void* lock)
{
	HeldMutex* slot = FindHeld(lock, true, true);
	if (slot == NULL)
		return B_NO_MEMORY;
	pthread_mutex_lock(&slot->mu);
	slot->recursion++;
	return B_OK;
}

extern "C" void
__recursive_lock_unlock(void* lock)
{
	HeldMutex* slot = FindHeld(lock, true, false);
	if (slot == NULL)
		return;
	slot->recursion--;
	pthread_mutex_unlock(&slot->mu);
}

extern "C" int32
__recursive_lock_get_recursion(void* lock)
{
	HeldMutex* slot = FindHeld(lock, true, false);
	if (slot == NULL)
		return 0;
	return slot->recursion;
}

extern "C" status_t
__init_once(int32* control, status_t (*initRoutine)(void*), void* data)
{
	/* locks.h: INIT_ONCE_INITIALIZED is -4. */
	if (control != NULL && *control == -4)
		return B_OK;
	status_t status = initRoutine != NULL ? initRoutine(data) : B_OK;
	if (status == B_OK && control != NULL)
		*control = -4;
	return status;
}

/* BFile talks to the storage kit's _kern_* file calls. libkanso owns the
   real table. These tests only read and write a settings file, so the
   descriptors are plain POSIX fds. */
extern "C" int
_kern_open(int fd, const char* path, int openMode, int perms)
{
	int result = (fd == AT_FDCWD || path == NULL || path[0] == '/')
		? open(path, openMode, perms)
		: openat(fd, path, openMode, perms);
	if (result < 0)
		return -errno;
	return result;
}

extern "C" status_t
_kern_close(int fd)
{
	if (close(fd) != 0)
		return -errno;
	return B_OK;
}

extern "C" ssize_t
_kern_read(int fd, off_t pos, void* buffer, size_t bufferSize)
{
	ssize_t result = pos < 0
		? read(fd, buffer, bufferSize)
		: pread(fd, buffer, bufferSize, pos);
	if (result < 0)
		return -errno;
	return result;
}

extern "C" ssize_t
_kern_write(int fd, off_t pos, const void* buffer, size_t bufferSize)
{
	ssize_t result = pos < 0
		? write(fd, buffer, bufferSize)
		: pwrite(fd, buffer, bufferSize, pos);
	if (result < 0)
		return -errno;
	return result;
}

extern "C" status_t
_kern_read_stat(int fd, const char* path, bool traverseLink, struct stat* st,
	size_t statSize)
{
	if (st == NULL || statSize < sizeof(struct stat))
		return B_BAD_VALUE;
	int flags = traverseLink ? 0 : AT_SYMLINK_NOFOLLOW;
	int result;
	if (path == NULL || path[0] == '\0')
		result = fstat(fd, st);
	else if (fd == AT_FDCWD || path[0] == '/')
		result = fstatat(AT_FDCWD, path, st, flags);
	else
		result = fstatat(fd, path, st, flags);
	if (result != 0)
		return -errno;
	return B_OK;
}
