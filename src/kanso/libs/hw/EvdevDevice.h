#pragma once

#include "EventAssembler.h"

#include <cstdint>

namespace kanso {

enum class DeviceKind {
	Keyboard,
	Mouse,
	Touchpad,
	Other
};

const char* DeviceKindName(DeviceKind kind);

// The arguments are EVIOCGBIT masks for EV_KEY, EV_REL and EV_ABS.
DeviceKind ClassifyDevice(const uint8_t* keys, int keysSize,
	const uint8_t* rel, int relSize, const uint8_t* absb, int absSize);

// One /dev/input/event node.
// Open tries O_RDWR so lock-key LEDs can be written, and falls back to
// O_RDONLY|O_NONBLOCK|O_CLOEXEC when write permission is denied.
// Grab is off until Grab(true). Adopt() takes ownership of a fd; a pipe
// works for tests because Drain stops on EAGAIN.
class EvdevDevice {
public:
	EvdevDevice();
	~EvdevDevice();

	EvdevDevice(const EvdevDevice&) = delete;
	EvdevDevice& operator=(const EvdevDevice&) = delete;

	int Open(const char* path);
	int Adopt(int fd);
	void Close();

	int Grab(bool on);
	int Drain(InputCallback callback, void* user);

	void SetKeyMap(KeyMap* keys);
	void SetScreen(int width, int height);

	DeviceKind Kind() const { return kind_; }
	bool HasMultitouch() const { return hasMt_; }
	bool Writable() const { return writable_; }
	bool Grabbed() const { return grabbed_; }
	int Fd() const { return fd_; }
	const char* Path() const { return path_; }
	const char* Name() const { return name_; }
	uint16_t Bus() const { return bus_; }
	uint16_t Vendor() const { return vendor_; }
	uint16_t Product() const { return product_; }
	uint16_t Version() const { return version_; }

private:
	void Probe();
	void EmitFrame(InputCallback callback, void* user);
	int WriteLeds();

	int fd_;
	bool writable_;
	bool grabbed_;
	bool hasMt_;
	DeviceKind kind_;
	char path_[256];
	char name_[256];
	uint16_t bus_;
	uint16_t vendor_;
	uint16_t product_;
	uint16_t version_;
	KeyMap* keys_;
	EventAssembler assembler_;
};

}  // namespace kanso
