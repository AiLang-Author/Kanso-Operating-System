#ifndef KANSO_JOYSTICK_PROBE_H
#define KANSO_JOYSTICK_PROBE_H

// What sysfs says about an input device, and the arithmetic BJoystick uses.
// No device is opened here.

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input.h>


namespace kanso {

// "capabilities" files hold hex words of 64 bits, the highest word first.
inline bool
CapabilityBit(const char* text, int bit)
{
	const char* end = text + strcspn(text, "\n");
	int word = bit / 64;
	while (end > text) {
		const char* start = end;
		while (start > text && start[-1] != ' ')
			start--;
		if (word-- == 0)
			return ((strtoull(start, NULL, 16) >> (bit % 64)) & 1) != 0;
		end = start;
		while (end > text && end[-1] == ' ')
			end--;
	}
	return false;
}


// Two axes and a joystick or gamepad button. That leaves out mice, touchpads,
// tablets and touch screens.
inline bool
IsController(const char* keys, const char* axes)
{
	if (!CapabilityBit(axes, ABS_X) || !CapabilityBit(axes, ABS_Y))
		return false;
	for (int code = BTN_JOYSTICK; code < BTN_DIGI; code++) {
		if (CapabilityBit(keys, code))
			return true;
	}
	return false;
}


// value within lo..hi, moved onto 0..range.
inline int
ScaleAxis(int value, int lo, int hi, int range)
{
	if (hi <= lo)
		return range / 2;
	if (value < lo)
		value = lo;
	if (value > hi)
		value = hi;
	return (int)(((int64_t)value - lo) * range / ((int64_t)hi - lo));
}


// 0 centered, 1 up, 3 right, 5 down, 7 left, the even numbers between.
inline uint8_t
HatDirection(int x, int y)
{
	static const uint8_t kDirection[3][3] = {
		{ 8, 1, 2 },
		{ 7, 0, 3 },
		{ 6, 5, 4 }
	};
	return kDirection[(y > 0) - (y < 0) + 1][(x > 0) - (x < 0) + 1];
}

}	// namespace kanso

#endif
