#include "KeyMap.h"

#include <linux/input-event-codes.h>

#include <gtest/gtest.h>

TEST(KeyMap, KnownCodes) {
	kanso::KeyMap map;
	EXPECT_EQ(map.KansoCode(KEY_A), 0x3cu);
	EXPECT_EQ(map.KansoCode(KEY_ESC), 0x01u);
	EXPECT_EQ(map.KansoCode(KEY_LEFTSHIFT), 0x4bu);
	EXPECT_EQ(map.KansoCode(KEY_RIGHTSHIFT), 0x56u);
	EXPECT_EQ(map.KansoCode(KEY_LEFTCTRL), 0x5cu);
	EXPECT_EQ(map.KansoCode(KEY_LEFTALT), 0x5du);
	EXPECT_EQ(map.KansoCode(KEY_SPACE), 0x5eu);
	EXPECT_EQ(map.KansoCode(KEY_F1), 0x02u);
	EXPECT_EQ(map.KansoCode(KEY_RIGHTCTRL), 0x60u);
	EXPECT_EQ(map.KansoCode(KEY_LEFTMETA), 0x66u);
	EXPECT_EQ(map.KansoCode(KEY_SYSRQ), 0x0eu);
	EXPECT_EQ(map.KansoCode(KEY_PAUSE), 0x10u);
	EXPECT_EQ(map.KansoCode(KEY_POWER), kanso::kKansoSystemPowerDown);
}

TEST(KeyMap, BothShifts) {
	kanso::KeyMap map;
	kanso::KeyMap::Result left = map.Apply(KEY_LEFTSHIFT, 1);
	EXPECT_EQ(left.kansoKey, 0x4bu);
	EXPECT_NE(left.modifiers & kanso::B_SHIFT_KEY, 0u);
	EXPECT_NE(left.modifiers & kanso::B_LEFT_SHIFT_KEY, 0u);
	EXPECT_EQ(left.modifiers & kanso::B_RIGHT_SHIFT_KEY, 0u);

	kanso::KeyMap::Result right = map.Apply(KEY_RIGHTSHIFT, 1);
	EXPECT_EQ(right.kansoKey, 0x56u);
	EXPECT_NE(right.modifiers & kanso::B_SHIFT_KEY, 0u);
	EXPECT_NE(right.modifiers & kanso::B_LEFT_SHIFT_KEY, 0u);
	EXPECT_NE(right.modifiers & kanso::B_RIGHT_SHIFT_KEY, 0u);

	kanso::KeyMap::Result up = map.Apply(KEY_LEFTSHIFT, 0);
	EXPECT_NE(up.modifiers & kanso::B_SHIFT_KEY, 0u);
	EXPECT_EQ(up.modifiers & kanso::B_LEFT_SHIFT_KEY, 0u);
	EXPECT_NE(up.modifiers & kanso::B_RIGHT_SHIFT_KEY, 0u);

	kanso::KeyMap::Result none = map.Apply(KEY_RIGHTSHIFT, 0);
	EXPECT_EQ(none.modifiers & kanso::B_SHIFT_KEY, 0u);
}

TEST(KeyMap, CtrlIsCommandAltIsControlMetaIsOption) {
	kanso::KeyMap map;
	kanso::KeyMap::Result ctrl = map.Apply(KEY_LEFTCTRL, 1);
	EXPECT_EQ(ctrl.kansoKey, 0x5cu);
	EXPECT_EQ(ctrl.modifiers, kanso::B_COMMAND_KEY | kanso::B_LEFT_COMMAND_KEY);
	map.Apply(KEY_LEFTCTRL, 0);

	kanso::KeyMap::Result alt = map.Apply(KEY_LEFTALT, 1);
	EXPECT_EQ(alt.kansoKey, 0x5du);
	EXPECT_EQ(alt.modifiers, kanso::B_CONTROL_KEY | kanso::B_LEFT_CONTROL_KEY);
	map.Apply(KEY_LEFTALT, 0);

	kanso::KeyMap::Result meta = map.Apply(KEY_LEFTMETA, 1);
	EXPECT_EQ(meta.kansoKey, 0x66u);
	EXPECT_EQ(meta.modifiers, kanso::B_OPTION_KEY | kanso::B_LEFT_OPTION_KEY);
}

// caps, scroll, num, shifts, commands, controls, options, menu
const uint32_t kAltShortcuts[kanso::KeyMap::kModifierKeyCount] = {
	0x3b, 0x0f, 0x22, 0x4b, 0x56, 0x5d, 0x67, 0x5c, 0x60, 0x66, 0x5f, 0x68
};

TEST(KeyMap, FollowsTheKeymap) {
	kanso::KeyMap map;
	map.SetModifierKeys(kAltShortcuts);
	EXPECT_NE(map.Apply(KEY_LEFTALT, 1).modifiers & kanso::B_LEFT_COMMAND_KEY, 0u);
	map.Apply(KEY_LEFTALT, 0);
	EXPECT_NE(map.Apply(KEY_RIGHTCTRL, 1).modifiers & kanso::B_RIGHT_CONTROL_KEY, 0u);
	map.Apply(KEY_RIGHTCTRL, 0);
	// AltGr
	EXPECT_NE(map.Apply(KEY_RIGHTALT, 1).modifiers & kanso::B_OPTION_KEY, 0u);
	EXPECT_EQ(map.Apply(KEY_RIGHTALT, 0).modifiers, 0u);
}

TEST(KeyMap, SwitchingWhileHeldLeavesNothingStuck) {
	kanso::KeyMap map;
	map.Apply(KEY_LEFTCTRL, 1);
	map.SetModifierKeys(kAltShortcuts);
	EXPECT_EQ(map.Modifiers(), kanso::B_CONTROL_KEY | kanso::B_LEFT_CONTROL_KEY);
	EXPECT_EQ(map.Apply(KEY_LEFTCTRL, 0).modifiers, 0u);
}

TEST(KeyMap, SysRqFollowsTheAltKeyItself) {
	kanso::KeyMap map;
	map.Apply(KEY_LEFTCTRL, 1);
	EXPECT_EQ(map.KansoCode(KEY_SYSRQ), 0x0eu);
	map.Apply(KEY_LEFTCTRL, 0);
	map.Apply(KEY_LEFTALT, 1);
	EXPECT_EQ(map.KansoCode(KEY_SYSRQ), 0x7eu);
}

TEST(KeyMap, CapsLockIgnoresRepeat) {
	kanso::KeyMap map;
	kanso::KeyMap::Result down = map.Apply(KEY_CAPSLOCK, 1);
	EXPECT_EQ(down.kansoKey, 0x3bu);
	EXPECT_NE(down.modifiers & kanso::B_CAPS_LOCK, 0u);
	EXPECT_TRUE(down.ledChanged);
	EXPECT_TRUE(map.TakeLedChanged());
	EXPECT_FALSE(map.TakeLedChanged());

	kanso::KeyMap::Result repeat = map.Apply(KEY_CAPSLOCK, 2);
	EXPECT_NE(repeat.modifiers & kanso::B_CAPS_LOCK, 0u);
	EXPECT_FALSE(repeat.ledChanged);

	kanso::KeyMap::Result up = map.Apply(KEY_CAPSLOCK, 0);
	EXPECT_NE(up.modifiers & kanso::B_CAPS_LOCK, 0u);

	kanso::KeyMap::Result again = map.Apply(KEY_CAPSLOCK, 1);
	EXPECT_EQ(again.modifiers & kanso::B_CAPS_LOCK, 0u);
	EXPECT_FALSE(map.CapsLock());
	EXPECT_TRUE(again.ledChanged);
}

TEST(KeyMap, AltRewritesPrintAndPause) {
	kanso::KeyMap map;
	map.Apply(KEY_LEFTALT, 1);
	kanso::KeyMap::Result print = map.Apply(KEY_SYSRQ, 1);
	EXPECT_EQ(print.kansoKey, 0x7eu);
	kanso::KeyMap::Result pause = map.Apply(KEY_PAUSE, 1);
	EXPECT_EQ(pause.kansoKey, 0x7fu);
}
