#include "EvdevDevice.h"
#include "DeviceBroker.h"

#include "Bits.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

namespace kanso {
namespace {

bool TestLetters(const uint8_t* keys, int len) {
	static const int kLetters[] = {
		KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
		KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
		KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
	};
	for (int code : kLetters) {
		if (TestBit(keys, len, code))
			return true;
	}
	return false;
}

}  // namespace

const char* DeviceKindName(DeviceKind kind) {
	switch (kind) {
		case DeviceKind::Keyboard:
			return "keyboard";
		case DeviceKind::Mouse:
			return "mouse";
		case DeviceKind::Touchpad:
			return "touchpad";
		case DeviceKind::Other:
			return "other";
	}
	return "other";
}

EvdevDevice::EvdevDevice()
	: fd_(-1),
	  writable_(false),
	  grabbed_(false),
	  hasMt_(false),
	  kind_(DeviceKind::Other),
	  bus_(0),
	  vendor_(0),
	  product_(0),
	  version_(0),
	  keys_(nullptr) {
	path_[0] = '\0';
	name_[0] = '\0';
}

EvdevDevice::~EvdevDevice() {
	Close();
}

void EvdevDevice::Close() {
	if (fd_ >= 0 && grabbed_) {
		// EVIOCGRAB takes the integer, not a pointer. The kernel treats
		// the argument itself as the grab flag.
		ioctl(fd_, EVIOCGRAB, 0);
		grabbed_ = false;
	}
	if (fd_ >= 0) {
		::close(fd_);
		fd_ = -1;
	}
	writable_ = false;
	hasMt_ = false;
	kind_ = DeviceKind::Other;
	bus_ = vendor_ = product_ = version_ = 0;
	path_[0] = '\0';
	name_[0] = '\0';
	assembler_.Reset();
	if (keys_ != nullptr)
		assembler_.SetKeyMap(keys_);
}

void EvdevDevice::SetKeyMap(KeyMap* keys) {
	keys_ = keys;
	assembler_.SetKeyMap(keys);
}

void EvdevDevice::SetScreen(int width, int height) {
	assembler_.SetScreen(width, height);
}

int EvdevDevice::Open(const char* path) {
	if (path == nullptr || path[0] == '\0')
		return -EINVAL;
	int fd = OpenDevice(path, O_RDWR | O_NONBLOCK);
	if (fd == -EACCES)
		fd = OpenDevice(path, O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return fd;
	int rc = Adopt(fd);
	if (rc != 0)
		return rc;
	snprintf(path_, sizeof(path_), "%s", path);
	return 0;
}

int EvdevDevice::Adopt(int fd) {
	if (fd < 0)
		return -EBADF;
	Close();
	int flags = fcntl(fd, F_GETFL);
	if (flags >= 0) {
		writable_ = (flags & O_ACCMODE) == O_RDWR;
		if ((flags & O_NONBLOCK) == 0)
			fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	} else {
		writable_ = false;
	}
	int fdFlags = fcntl(fd, F_GETFD);
	if (fdFlags >= 0)
		fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);

	fd_ = fd;
	int clk = CLOCK_MONOTONIC;
	ioctl(fd_, EVIOCSCLOCKID, &clk);
	Probe();
	if (keys_ != nullptr)
		assembler_.SetKeyMap(keys_);
	return 0;
}

DeviceKind ClassifyDevice(const uint8_t* keys, int keysSize,
	const uint8_t* rel, int relSize, const uint8_t* absb, int absSize) {
	if (TestLetters(keys, keysSize))
		return DeviceKind::Keyboard;

	bool absXY = TestBit(absb, absSize, ABS_X)
		&& TestBit(absb, absSize, ABS_Y);
	// A stick reports ABS_X and ABS_Y like a touchpad. Games read the node
	// themselves, so it must not be grabbed.
	if (absXY) {
		for (int code = BTN_JOYSTICK; code < BTN_DIGI; code++) {
			if (TestBit(keys, keysSize, code))
				return DeviceKind::Other;
		}
	}

	// The ACPI power button is a key device with KEY_POWER and no letters;
	// it reads as a keyboard so input_server sees the press.
	if (TestBit(keys, keysSize, KEY_POWER))
		return DeviceKind::Keyboard;
	if (TestBit(rel, relSize, REL_X) && TestBit(rel, relSize, REL_Y)
		&& TestBit(keys, keysSize, BTN_LEFT))
		return DeviceKind::Mouse;
	if (absXY || (TestBit(absb, absSize, ABS_MT_POSITION_X)
			&& TestBit(absb, absSize, ABS_MT_POSITION_Y)))
		return DeviceKind::Touchpad;
	return DeviceKind::Other;
}

void EvdevDevice::Probe() {
	kind_ = DeviceKind::Other;
	hasMt_ = false;
	memset(name_, 0, sizeof(name_));
	if (ioctl(fd_, EVIOCGNAME(sizeof(name_) - 1), name_) < 0)
		name_[0] = '\0';
	name_[sizeof(name_) - 1] = '\0';

	input_id id;
	memset(&id, 0, sizeof(id));
	if (ioctl(fd_, EVIOCGID, &id) == 0) {
		bus_ = id.bustype;
		vendor_ = id.vendor;
		product_ = id.product;
		version_ = id.version;
	}

	uint8_t types[(EV_MAX + 7) / 8 + 1];
	uint8_t keys[(KEY_MAX + 7) / 8 + 1];
	uint8_t rel[(REL_MAX + 7) / 8 + 1];
	uint8_t absb[(ABS_MAX + 7) / 8 + 1];
	memset(types, 0, sizeof(types));
	memset(keys, 0, sizeof(keys));
	memset(rel, 0, sizeof(rel));
	memset(absb, 0, sizeof(absb));
	ioctl(fd_, EVIOCGBIT(0, sizeof(types)), types);
	ioctl(fd_, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(fd_, EVIOCGBIT(EV_REL, sizeof(rel)), rel);
	ioctl(fd_, EVIOCGBIT(EV_ABS, sizeof(absb)), absb);
	(void)types;

	bool absXY = TestBit(absb, (int)sizeof(absb), ABS_X)
		&& TestBit(absb, (int)sizeof(absb), ABS_Y);
	bool mt = TestBit(absb, (int)sizeof(absb), ABS_MT_POSITION_X)
		&& TestBit(absb, (int)sizeof(absb), ABS_MT_POSITION_Y);
	hasMt_ = mt;

	kind_ = ClassifyDevice(keys, (int)sizeof(keys), rel, (int)sizeof(rel),
		absb, (int)sizeof(absb));

	bool useMt = !absXY && mt;
	assembler_.SetMtOnly(useMt);
	if (absXY || mt) {
		int xCode = useMt ? ABS_MT_POSITION_X : ABS_X;
		int yCode = useMt ? ABS_MT_POSITION_Y : ABS_Y;
		input_absinfo info;
		memset(&info, 0, sizeof(info));
		if (ioctl(fd_, EVIOCGABS(xCode), &info) == 0)
			assembler_.SetAbsRange(0, info.minimum, info.maximum);
		memset(&info, 0, sizeof(info));
		if (ioctl(fd_, EVIOCGABS(yCode), &info) == 0)
			assembler_.SetAbsRange(1, info.minimum, info.maximum);
	}
}

int EvdevDevice::Grab(bool on) {
	if (fd_ < 0)
		return -EBADF;
	if (on == grabbed_)
		return 0;
	if (ioctl(fd_, EVIOCGRAB, on ? 1 : 0) < 0)
		return -errno;
	grabbed_ = on;
	return 0;
}

void EvdevDevice::EmitFrame(InputCallback callback, void* user) {
	int n = assembler_.FrameCount();
	for (int i = 0; i < n; i++) {
		if (callback != nullptr)
			callback(assembler_.FrameAt(i), user);
	}
	if (keys_ != nullptr && keys_->TakeLedChanged() && kind_ == DeviceKind::Keyboard)
		WriteLeds();
}

int EvdevDevice::WriteLeds() {
	if (fd_ < 0 || !writable_ || keys_ == nullptr)
		return 0;
	input_event ev[4];
	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_LED;
	ev[0].code = LED_NUML;
	ev[0].value = keys_->NumLock() ? 1 : 0;
	ev[1].type = EV_LED;
	ev[1].code = LED_CAPSL;
	ev[1].value = keys_->CapsLock() ? 1 : 0;
	ev[2].type = EV_LED;
	ev[2].code = LED_SCROLLL;
	ev[2].value = keys_->ScrollLock() ? 1 : 0;
	ev[3].type = EV_SYN;
	ev[3].code = SYN_REPORT;
	ev[3].value = 0;
	ssize_t n = ::write(fd_, ev, sizeof(ev));
	if (n < 0) {
		if (errno == EAGAIN || errno == EACCES || errno == EPERM || errno == EINVAL)
			return 0;
		return -errno;
	}
	return 0;
}

int EvdevDevice::Drain(InputCallback callback, void* user) {
	if (fd_ < 0)
		return -EBADF;
	input_event buf[32];
	for (;;) {
		ssize_t n = ::read(fd_, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (n == 0)
			break;
		if (n % (ssize_t)sizeof(input_event) != 0)
			return -EIO;
		int count = (int)(n / (ssize_t)sizeof(input_event));
		for (int i = 0; i < count; i++) {
			int pr = assembler_.Push(buf[i]);
			if (pr == EventAssembler::Frame) {
				EmitFrame(callback, user);
			} else if (pr == EventAssembler::NeedResync) {
				uint8_t keys[(KEY_MAX + 7) / 8 + 1];
				memset(keys, 0, sizeof(keys));
				if (ioctl(fd_, EVIOCGKEY(sizeof(keys)), keys) == 0) {
					assembler_.ApplyResync(keys, (int)sizeof(keys));
					EmitFrame(callback, user);
				}
			}
		}
	}
	return 0;
}

}  // namespace kanso
