#pragma once

#include <cstdint>

namespace kanso {

// Modifier masks copied from Kanso's InterfaceDefs.h. Values only.
// Kanso's Alt keys are the command keys. The Windows/Meta keys are option.
constexpr uint32_t B_SHIFT_KEY = 0x00000001;
constexpr uint32_t B_COMMAND_KEY = 0x00000002;
constexpr uint32_t B_CONTROL_KEY = 0x00000004;
constexpr uint32_t B_CAPS_LOCK = 0x00000008;
constexpr uint32_t B_SCROLL_LOCK = 0x00000010;
constexpr uint32_t B_NUM_LOCK = 0x00000020;
constexpr uint32_t B_OPTION_KEY = 0x00000040;
constexpr uint32_t B_MENU_KEY = 0x00000080;
constexpr uint32_t B_LEFT_SHIFT_KEY = 0x00000100;
constexpr uint32_t B_RIGHT_SHIFT_KEY = 0x00000200;
constexpr uint32_t B_LEFT_COMMAND_KEY = 0x00000400;
constexpr uint32_t B_RIGHT_COMMAND_KEY = 0x00000800;
constexpr uint32_t B_LEFT_CONTROL_KEY = 0x00001000;
constexpr uint32_t B_RIGHT_CONTROL_KEY = 0x00002000;
constexpr uint32_t B_LEFT_OPTION_KEY = 0x00004000;
constexpr uint32_t B_RIGHT_OPTION_KEY = 0x00008000;

// Raw key codes from headers/private/input/keyboard_mouse_driver.h.
constexpr uint32_t kKansoPrint = 0x0e;
constexpr uint32_t kKansoScroll = 0x0f;
constexpr uint32_t kKansoPause = 0x10;
constexpr uint32_t kKansoNumLock = 0x22;
constexpr uint32_t kKansoCapsLock = 0x3b;
constexpr uint32_t kKansoShiftL = 0x4b;
constexpr uint32_t kKansoShiftR = 0x56;
constexpr uint32_t kKansoControlL = 0x5c;
constexpr uint32_t kKansoCommandL = 0x5d;
constexpr uint32_t kKansoCommandR = 0x5f;
constexpr uint32_t kKansoControlR = 0x60;
constexpr uint32_t kKansoOptionL = 0x66;
constexpr uint32_t kKansoOptionR = 0x67;
constexpr uint32_t kKansoMenu = 0x68;
constexpr uint32_t kKansoSysRq = 0x7e;
constexpr uint32_t kKansoBreak = 0x7f;

// Linux KEY_POWER, the power button. Haiku's EvdevKeymap.h stores it as the
// HID Generic Desktop usage System Power Down: page 0x01, usage 0x81.
constexpr uint32_t kKansoSystemPowerDown = 0x00010081;

}  // namespace kanso
