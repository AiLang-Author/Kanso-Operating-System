#include <gtest/gtest.h>

#include <Joystick.h>

#include "device/JoystickProbe.h"

using namespace kanso;


TEST(Joystick, CapabilityWordsAreHighestFirst) {
	EXPECT_TRUE(CapabilityBit("10000000000000 0", 64 + 52));
	EXPECT_FALSE(CapabilityBit("10000000000000 0", 52));
	EXPECT_TRUE(CapabilityBit("3003f\n", ABS_X));
	EXPECT_TRUE(CapabilityBit("3003f", ABS_HAT0Y));
	EXPECT_FALSE(CapabilityBit("3003f", 200));
	EXPECT_FALSE(CapabilityBit("", 0));
}


TEST(Joystick, OnlyControllersCount) {
	// BTN_SOUTH is 0x130: word 4, bit 48.
	const char* pad = "7fff000000000000 0 0 0 0";
	// BTN_LEFT is 0x110: word 4, bit 16. BTN_TOUCH is 0x14a: word 5, bit 10.
	const char* mouse = "70000 0 0 0 0";
	const char* touch = "400 0 0 0 0 0";
	EXPECT_TRUE(IsController(pad, "3003f"));
	EXPECT_FALSE(IsController(pad, "0"));
	EXPECT_FALSE(IsController(mouse, "3"));
	EXPECT_FALSE(IsController(touch, "3"));
}


TEST(Joystick, AxesReachBothEnds) {
	EXPECT_EQ(ScaleAxis(0, 0, 65535, 4096), 0);
	EXPECT_EQ(ScaleAxis(65535, 0, 65535, 4096), 4096);
	EXPECT_EQ(ScaleAxis(0, -32768, 32767, 65535), 32768);
	EXPECT_EQ(ScaleAxis(99, 0, 10, 65535), 65535);
	EXPECT_EQ(ScaleAxis(5, 0, 0, 4096), 2048);
	EXPECT_EQ(ScaleAxis(INT32_MAX, INT32_MIN, INT32_MAX, 65535), 65535);
}


TEST(Joystick, HatsTurnClockwise) {
	EXPECT_EQ(HatDirection(0, 0), 0);
	EXPECT_EQ(HatDirection(0, -1), 1);
	EXPECT_EQ(HatDirection(1, -1), 2);
	EXPECT_EQ(HatDirection(1, 0), 3);
	EXPECT_EQ(HatDirection(0, 1), 5);
	EXPECT_EQ(HatDirection(-1, 0), 7);
}


TEST(Joystick, ClosedJoystickRefuses) {
	BJoystick joystick;
	int16 axes[16];
	EXPECT_NE(joystick.Open("joystick0"), B_OK);
	EXPECT_NE(joystick.Open("nothing"), B_OK);
	EXPECT_NE(joystick.Update(), B_OK);
	EXPECT_NE(joystick.GetAxisValues(axes), B_OK);
	EXPECT_EQ(joystick.CountAxes(), 0);
	uint16 bus, vendor, product, version;
	EXPECT_NE(joystick.GetControllerID(&bus, &vendor, &product, &version),
		B_OK);
	EXPECT_EQ(joystick.ButtonCode(0), -1);
	EXPECT_EQ(joystick.AxisCode(0), -1);
	EXPECT_EQ(joystick.horizontal, 2048);
}
