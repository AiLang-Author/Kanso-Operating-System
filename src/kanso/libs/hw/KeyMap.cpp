#include "KeyMap.h"

#include <linux/input-event-codes.h>

namespace kanso {

namespace {

// Linux KEY codes 1..83. Same index as Kanso kATKeycodeMap[code - 1]
// (headers/private/input/ATKeymap.h). Linux KEY_* for this block matches
// PC set-1 scancodes.
const uint8_t kAt1[83] = {
	0x01, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a,
	0x1b, 0x1c, 0x1d, 0x1e, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b,
	0x2c, 0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x47, 0x5c, 0x3c,
	0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
	0x11, 0x4b, 0x33, 0x4c, 0x4d, 0x4e, 0x4f, 0x50, 0x51, 0x52,
	0x53, 0x54, 0x55, 0x56, 0x24, 0x5d, 0x5e, 0x3b, 0x02, 0x03,
	0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x22, 0x0f,
	0x37, 0x38, 0x39, 0x25, 0x48, 0x49, 0x4a, 0x3a, 0x58, 0x59,
	0x5a, 0x64, 0x65
};

// Linux KEY codes 84..139. Index 0 is code 84.
// From headers/private/input/EvdevKeymap.h. Slots Kanso stores as a HID
// usage-page encoding are 0 here.
const uint8_t kEvdev84[56] = {
	0x00, 0x11, 0x69, 0x0c, 0x0d, 0x6b, 0x00, 0x00,
	0x6d, 0x6e, 0x6c, 0x00, 0x5b, 0x60, 0x23, 0x0e,
	0x5f, 0x00, 0x20, 0x57, 0x21, 0x61, 0x63, 0x35,
	0x62, 0x36, 0x1f, 0x34, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x6a, 0x00, 0x10, 0x00, 0x70, 0x00, 0x00,
	0x6a, 0x66, 0x67, 0x68, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x68
};

uint32_t ModifierBit(uint32_t kanso) {
	switch (kanso) {
		case kKansoShiftL:
			return B_LEFT_SHIFT_KEY;
		case kKansoShiftR:
			return B_RIGHT_SHIFT_KEY;
		case kKansoControlL:
			return B_LEFT_CONTROL_KEY;
		case kKansoControlR:
			return B_RIGHT_CONTROL_KEY;
		case kKansoCommandL:
			return B_LEFT_COMMAND_KEY;
		case kKansoCommandR:
			return B_RIGHT_COMMAND_KEY;
		case kKansoOptionL:
			return B_LEFT_OPTION_KEY;
		case kKansoOptionR:
			return B_RIGHT_OPTION_KEY;
		case kKansoMenu:
			return B_MENU_KEY;
		default:
			return 0;
	}
}

uint32_t LockBit(uint32_t kanso) {
	switch (kanso) {
		case kKansoCapsLock:
			return B_CAPS_LOCK;
		case kKansoNumLock:
			return B_NUM_LOCK;
		case kKansoScroll:
			return B_SCROLL_LOCK;
		default:
			return 0;
	}
}

}  // namespace

KeyMap::KeyMap()
	: held_(0),
	  locks_(0),
	  modifiers_(0),
	  ledChanged_(false) {
}

void KeyMap::Reset() {
	held_ = 0;
	locks_ = 0;
	modifiers_ = 0;
	ledChanged_ = false;
}

uint32_t KeyMap::KansoCode(uint16_t linuxCode) const {
	uint32_t key = 0;
	if (linuxCode >= 1 && linuxCode <= 83)
		key = kAt1[linuxCode - 1];
	else if (linuxCode == KEY_POWER)
		key = kKansoSystemPowerDown;
	else if (linuxCode >= 84 && linuxCode < 84 + (uint16_t)sizeof(kEvdev84))
		key = kEvdev84[linuxCode - 84];
	// KeyboardProtocolHandler: Alt rewrites PrintScreen and Pause.
	// Alt is B_COMMAND_KEY on Kanso, not B_OPTION_KEY.
	if ((modifiers_ & B_COMMAND_KEY) != 0) {
		if (key == kKansoPrint)
			key = kKansoSysRq;
		else if (key == kKansoPause)
			key = kKansoBreak;
	}
	return key;
}

void KeyMap::Compose() {
	uint32_t m = held_ | locks_;
	if ((held_ & (B_LEFT_SHIFT_KEY | B_RIGHT_SHIFT_KEY)) != 0)
		m |= B_SHIFT_KEY;
	if ((held_ & (B_LEFT_CONTROL_KEY | B_RIGHT_CONTROL_KEY)) != 0)
		m |= B_CONTROL_KEY;
	if ((held_ & (B_LEFT_COMMAND_KEY | B_RIGHT_COMMAND_KEY)) != 0)
		m |= B_COMMAND_KEY;
	if ((held_ & (B_LEFT_OPTION_KEY | B_RIGHT_OPTION_KEY)) != 0)
		m |= B_OPTION_KEY;
	modifiers_ = m;
}

KeyMap::Result KeyMap::Apply(uint16_t linuxCode, int value) {
	Result result;
	result.kansoKey = KansoCode(linuxCode);
	uint32_t lock = LockBit(result.kansoKey);
	uint32_t mod = ModifierBit(result.kansoKey);
	if (lock != 0) {
		if (value == 1) {
			if ((locks_ & lock) != 0)
				locks_ &= ~lock;
			else
				locks_ |= lock;
			ledChanged_ = true;
			Compose();
		}
	} else if (mod != 0) {
		if (value == 0)
			held_ &= ~mod;
		else
			held_ |= mod;
		Compose();
	}
	result.modifiers = modifiers_;
	result.ledChanged = ledChanged_;
	return result;
}

bool KeyMap::TakeLedChanged() {
	bool changed = ledChanged_;
	ledChanged_ = false;
	return changed;
}

}  // namespace kanso
