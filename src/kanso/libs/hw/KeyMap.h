#pragma once

#include "KeyCodes.h"

#include <cstdint>

namespace kanso {

// Linux KEY_* to Kanso raw key, plus modifier and lock state.
// Codes come from Kanso's evdev_to_kanso_keymap. HID usage-page encodings
// are stored as 0; they are not 8-bit raw keycodes.
class KeyMap {
public:
	struct Result {
		uint32_t kansoKey;
		uint32_t modifiers;
		bool ledChanged;
	};

	// Which key is which modifier, in the order key_map stores them:
	// caps, scroll, num, then left and right shift, command, control and
	// option, then menu. The values are Kanso key codes; 0 is no key.
	enum { kModifierKeyCount = 12 };

	// Starts with Ctrl as the shortcut key (B_COMMAND_KEY) and Alt as
	// B_CONTROL_KEY, the same as the shipped keymaps.
	KeyMap();

	// Keys that are down stay down and get their new meaning.
	void SetModifierKeys(const uint32_t keys[kModifierKeyCount]);

	// Lookup only. Uses modifiers already held, so Alt+PrintScreen is SysRq.
	uint32_t KansoCode(uint16_t linuxCode) const;

	// value is the evdev value: 0 up, 1 down, 2 repeat.
	// Lock keys toggle only on 1. Both shift keys set B_SHIFT_KEY.
	Result Apply(uint16_t linuxCode, int value);

	uint32_t Modifiers() const { return modifiers_; }
	bool CapsLock() const { return (locks_ & B_CAPS_LOCK) != 0; }
	bool NumLock() const { return (locks_ & B_NUM_LOCK) != 0; }
	bool ScrollLock() const { return (locks_ & B_SCROLL_LOCK) != 0; }

	// True once since the last call if a lock LED should be rewritten.
	bool TakeLedChanged();

	void Reset();

private:
	void Compose();
	int ModifierIndex(uint32_t kansoKey) const;
	bool IsDown(uint32_t key) const {
		return key != 0 && key < 128
			&& (down_[key / 32] & (1u << (key % 32))) != 0;
	}

	uint32_t keys_[kModifierKeyCount];
	// One bit per key code that is down.
	uint32_t down_[4];
	uint32_t locks_;
	uint32_t modifiers_;
	bool ledChanged_;
};

}  // namespace kanso
