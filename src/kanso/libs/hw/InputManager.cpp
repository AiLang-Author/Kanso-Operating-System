#include "InputManager.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <dirent.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

namespace kanso {
namespace {

constexpr uint32_t kInotifySlot = 0xffffffffu;

bool IsEventNode(const char* name) {
	if (name == nullptr || strncmp(name, "event", 5) != 0)
		return false;
	if (name[5] < '0' || name[5] > '9')
		return false;
	for (const char* p = name + 5; *p != '\0'; p++) {
		if (*p < '0' || *p > '9')
			return false;
	}
	return true;
}

}  // namespace

InputManager::InputManager()
	: epfd_(-1),
	  infd_(-1),
	  screenW_(0),
	  screenH_(0),
	  denied_(0) {
	dir_[0] = '\0';
	for (int i = 0; i < kMaxDevices; i++) {
		slots_[i].used = false;
		slots_[i].polled = false;
	}
}

InputManager::~InputManager() {
	Close();
}

void InputManager::Close() {
	for (int i = 0; i < kMaxDevices; i++) {
		if (!slots_[i].used)
			continue;
		if (slots_[i].polled && epfd_ >= 0)
			epoll_ctl(epfd_, EPOLL_CTL_DEL, slots_[i].dev.Fd(), nullptr);
		slots_[i].dev.Close();
		slots_[i].used = false;
		slots_[i].polled = false;
	}
	if (infd_ >= 0) {
		::close(infd_);
		infd_ = -1;
	}
	if (epfd_ >= 0) {
		::close(epfd_);
		epfd_ = -1;
	}
	denied_ = 0;
	dir_[0] = '\0';
}

int InputManager::Open(const char* dir) {
	Close();
	if (dir == nullptr || dir[0] == '\0')
		return -EINVAL;

	size_t len = strlen(dir);
	if (len > 0 && dir[len - 1] == '/')
		len--;
	if (len == 0 || len >= sizeof(dir_))
		return -ENAMETOOLONG;
	memcpy(dir_, dir, len);
	dir_[len] = '\0';

	epfd_ = epoll_create1(EPOLL_CLOEXEC);
	if (epfd_ < 0) {
		int err = -errno;
		Close();
		return err;
	}

	infd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (infd_ >= 0) {
		int watch = inotify_add_watch(infd_, dir_,
			IN_CREATE | IN_DELETE | IN_ATTRIB);
		if (watch < 0) {
			::close(infd_);
			infd_ = -1;
		} else {
			epoll_event ee;
			memset(&ee, 0, sizeof(ee));
			ee.events = EPOLLIN;
			ee.data.u32 = kInotifySlot;
			if (epoll_ctl(epfd_, EPOLL_CTL_ADD, infd_, &ee) < 0) {
				::close(infd_);
				infd_ = -1;
			}
		}
	}

	DIR* dp = opendir(dir_);
	if (dp == nullptr) {
		int err = -errno;
		Close();
		return err;
	}
	while (dirent* de = readdir(dp)) {
		if (!IsEventNode(de->d_name))
			continue;
		char path[512];
		int n = snprintf(path, sizeof(path), "%s/%s", dir_, de->d_name);
		if (n < 0 || n >= (int)sizeof(path))
			continue;
		AddPath(path);
	}
	closedir(dp);
	return 0;
}

int InputManager::FindFree() const {
	for (int i = 0; i < kMaxDevices; i++) {
		if (!slots_[i].used)
			return i;
	}
	return -1;
}

int InputManager::FindPath(const char* path) const {
	for (int i = 0; i < kMaxDevices; i++) {
		if (slots_[i].used && strcmp(slots_[i].dev.Path(), path) == 0)
			return i;
	}
	return -1;
}

int InputManager::AddPath(const char* path) {
	if (FindPath(path) >= 0)
		return 0;
	int slot = FindFree();
	if (slot < 0)
		return -ENOSPC;

	int rc = -EIO;
	for (int attempt = 0; attempt < 5; attempt++) {
		rc = slots_[slot].dev.Open(path);
		if (rc != -EACCES)
			break;
		if (attempt == 4)
			break;
		timespec ts;
		ts.tv_sec = 0;
		ts.tv_nsec = 20L * 1000L * 1000L;
		nanosleep(&ts, nullptr);
	}
	if (rc != 0) {
		if (rc == -EACCES)
			denied_++;
		slots_[slot].dev.Close();
		return rc;
	}

	slots_[slot].used = true;
	slots_[slot].polled = false;
	slots_[slot].dev.SetKeyMap(&keys_);
	slots_[slot].dev.SetScreen(screenW_, screenH_);
	if (slots_[slot].dev.Kind() != DeviceKind::Other) {
		epoll_event ee;
		memset(&ee, 0, sizeof(ee));
		ee.events = EPOLLIN;
		ee.data.u32 = (uint32_t)slot;
		if (epoll_ctl(epfd_, EPOLL_CTL_ADD, slots_[slot].dev.Fd(), &ee) == 0)
			slots_[slot].polled = true;
	}
	return 0;
}

void InputManager::RemovePath(const char* path) {
	int slot = FindPath(path);
	if (slot < 0)
		return;
	if (slots_[slot].polled && epfd_ >= 0)
		epoll_ctl(epfd_, EPOLL_CTL_DEL, slots_[slot].dev.Fd(), nullptr);
	slots_[slot].dev.Close();
	slots_[slot].used = false;
	slots_[slot].polled = false;
}

void InputManager::HandleWatchName(uint32_t mask, const char* name) {
	if (!IsEventNode(name))
		return;
	char path[512];
	int n = snprintf(path, sizeof(path), "%s/%s", dir_, name);
	if (n < 0 || n >= (int)sizeof(path))
		return;
	if ((mask & IN_DELETE) != 0) {
		RemovePath(path);
		return;
	}
	if ((mask & (IN_CREATE | IN_ATTRIB)) != 0)
		AddPath(path);
}

int InputManager::HandleInotify() {
	if (infd_ < 0)
		return 0;
	char buf[4096];
	for (;;) {
		ssize_t n = ::read(infd_, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return 0;
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (n == 0)
			return 0;
		ssize_t off = 0;
		while (off < n) {
			if ((size_t)(n - off) < sizeof(inotify_event))
				break;
			inotify_event ev;
			memcpy(&ev, buf + off, sizeof(ev));
			if ((size_t)(n - off) < sizeof(inotify_event) + ev.len)
				break;
			if (ev.len > 0)
				HandleWatchName(ev.mask, buf + off + sizeof(inotify_event));
			off += (ssize_t)(sizeof(inotify_event) + ev.len);
		}
	}
}

void InputManager::Thunk(const InputEvent& event, void* user) {
	DispatchCtx* ctx = static_cast<DispatchCtx*>(user);
	InputEvent out = event;
	ctx->self->Adjust(&out);
	if (ctx->callback != nullptr)
		ctx->callback(out, ctx->user);
}

void InputManager::Adjust(InputEvent* event) {
	if (event->type == InputEvent::MouseMove) {
		pointer_.Move(event->dx, event->dy);
		event->absX = (float)pointer_.X();
		event->absY = (float)pointer_.Y();
	} else if (event->type == InputEvent::MouseAbs) {
		pointer_.SetAbs(event->absX, event->absY);
		event->absX = (float)pointer_.X();
		event->absY = (float)pointer_.Y();
	} else if (event->type == InputEvent::MouseButton
		|| event->type == InputEvent::Wheel) {
		event->absX = (float)pointer_.X();
		event->absY = (float)pointer_.Y();
	}
}

int InputManager::Dispatch(InputCallback callback, void* user) {
	if (epfd_ < 0)
		return -ENODEV;
	epoll_event evs[40];
	int n = epoll_wait(epfd_, evs, 40, 0);
	if (n < 0) {
		if (errno == EINTR)
			return 0;
		return -errno;
	}
	DispatchCtx ctx;
	ctx.self = this;
	ctx.callback = callback;
	ctx.user = user;
	for (int i = 0; i < n; i++) {
		if (evs[i].data.u32 == kInotifySlot) {
			int rc = HandleInotify();
			if (rc != 0)
				return rc;
			continue;
		}
		uint32_t slot = evs[i].data.u32;
		if (slot >= (uint32_t)kMaxDevices || !slots_[slot].used)
			continue;
		int rc = slots_[slot].dev.Drain(&InputManager::Thunk, &ctx);
		if (rc == -ENODEV || rc == -EBADF) {
			char path[256];
			snprintf(path, sizeof(path), "%s", slots_[slot].dev.Path());
			RemovePath(path);
			// PID 1 revokes a session's input files when it sets the
			// session aside (EVIOCREVOKE reads as ENODEV). The session
			// is back on the glass when it reads that, so open the node
			// again. An unplugged device fails to open and stays gone.
			AddPath(path);
		}
	}
	return 0;
}

int InputManager::SetScreen(int width, int height) {
	screenW_ = width;
	screenH_ = height;
	pointer_.SetScreen(width, height);
	for (int i = 0; i < kMaxDevices; i++) {
		if (slots_[i].used)
			slots_[i].dev.SetScreen(width, height);
	}
	return 0;
}

void InputManager::PlacePointer(int x, int y) {
	pointer_.Place(x, y);
}

int InputManager::DeviceCount() const {
	int n = 0;
	for (int i = 0; i < kMaxDevices; i++) {
		if (slots_[i].used)
			n++;
	}
	return n;
}

EvdevDevice* InputManager::DeviceAt(int index) {
	int n = 0;
	for (int i = 0; i < kMaxDevices; i++) {
		if (!slots_[i].used)
			continue;
		if (n == index)
			return &slots_[i].dev;
		n++;
	}
	return nullptr;
}

const EvdevDevice* InputManager::DeviceAt(int index) const {
	int n = 0;
	for (int i = 0; i < kMaxDevices; i++) {
		if (!slots_[i].used)
			continue;
		if (n == index)
			return &slots_[i].dev;
		n++;
	}
	return nullptr;
}

int InputManager::GrabAll(bool on) {
	int rc = 0;
	for (int i = 0; i < kMaxDevices; i++) {
		if (!slots_[i].used || slots_[i].dev.Kind() == DeviceKind::Other)
			continue;
		int one = slots_[i].dev.Grab(on);
		if (one != 0 && rc == 0)
			rc = one;
	}
	return rc;
}

}  // namespace kanso
