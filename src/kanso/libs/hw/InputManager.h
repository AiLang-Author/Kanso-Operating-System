#pragma once

#include "EvdevDevice.h"
#include "PointerTracker.h"

namespace kanso {

// Scans /dev/input/event*, watches the directory with inotify, and exposes
// one epoll fd. A server adds Fd() to its own loop and calls Dispatch().
// The cursor is accumulated here so every pointer event carries both a
// delta and an absolute position.
class InputManager {
public:
	static constexpr int kMaxDevices = 32;

	InputManager();
	~InputManager();

	InputManager(const InputManager&) = delete;
	InputManager& operator=(const InputManager&) = delete;

	// dir is the device directory, usually "/dev/input".
	// inotify failure is not fatal: already-present nodes are still opened.
	int Open(const char* dir = "/dev/input");
	void Close();

	int Fd() const { return epfd_; }
	// epoll_wait(timeout 0) and drain every ready device.
	int Dispatch(InputCallback callback, void* user);

	int SetScreen(int width, int height);
	void PlacePointer(int x, int y);
	int PointerX() const { return pointer_.X(); }
	int PointerY() const { return pointer_.Y(); }

	// See KeyMap. Call it on the thread that calls Dispatch().
	void SetModifierKeys(const uint32_t keys[KeyMap::kModifierKeyCount]) {
		keys_.SetModifierKeys(keys);
	}

	int DeviceCount() const;
	EvdevDevice* DeviceAt(int index);
	const EvdevDevice* DeviceAt(int index) const;

	// Event nodes that stayed EACCES after retries.
	int DeniedCount() const { return denied_; }

	// Grab every device that is not Other. Default is off.
	int GrabAll(bool on);

private:
	struct Slot {
		bool used;
		bool polled;
		EvdevDevice dev;
	};

	int AddPath(const char* path);
	void RemovePath(const char* path);
	int FindPath(const char* path) const;
	int FindFree() const;
	int HandleInotify();
	void HandleWatchName(uint32_t mask, const char* name);
	static void Thunk(const InputEvent& event, void* user);

	struct DispatchCtx {
		InputManager* self;
		InputCallback callback;
		void* user;
	};

	void Adjust(InputEvent* event);

	// keys_ is declared before slots_ so devices are destroyed first.
	// A device only stores the KeyMap pointer; it must not outlive the map.
	KeyMap keys_;
	PointerTracker pointer_;
	Slot slots_[kMaxDevices];
	int epfd_;
	int infd_;
	int screenW_;
	int screenH_;
	int denied_;
	char dir_[256];
};

}  // namespace kanso
