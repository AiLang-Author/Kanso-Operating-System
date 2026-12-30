#include "EvdevDevice.h"

#include <cstring>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/input.h>
#include <unistd.h>

namespace {

struct Sink {
	kanso::InputEvent ev;
	int n;
};

void OnEvent(const kanso::InputEvent& ev, void* user) {
	Sink* sink = static_cast<Sink*>(user);
	sink->ev = ev;
	sink->n++;
}

}  // namespace

TEST(EvdevDrain, PipeFeedsKeyUntilEagain) {
	int fds[2];
	ASSERT_EQ(pipe(fds), 0);

	kanso::KeyMap map;
	kanso::EvdevDevice dev;
	dev.SetKeyMap(&map);
	ASSERT_EQ(dev.Adopt(fds[0]), 0);
	EXPECT_EQ(dev.Kind(), kanso::DeviceKind::Other);

	input_event evs[2];
	memset(evs, 0, sizeof(evs));
	evs[0].type = EV_KEY;
	evs[0].code = KEY_ESC;
	evs[0].value = 1;
	evs[0].time.tv_sec = 5;
	evs[0].time.tv_usec = 250;
	evs[1].type = EV_SYN;
	evs[1].code = SYN_REPORT;
	ASSERT_EQ(::write(fds[1], evs, sizeof(evs)), (ssize_t)sizeof(evs));

	Sink sink;
	memset(&sink, 0, sizeof(sink));
	ASSERT_EQ(dev.Drain(&OnEvent, &sink), 0);
	EXPECT_EQ(sink.n, 1);
	EXPECT_EQ(sink.ev.type, kanso::InputEvent::KeyDown);
	EXPECT_EQ(sink.ev.kansoKey, 0x01u);
	EXPECT_EQ(sink.ev.timeUs, 5000250ull);

	// A second drain hits EAGAIN and stays quiet.
	sink.n = 0;
	ASSERT_EQ(dev.Drain(&OnEvent, &sink), 0);
	EXPECT_EQ(sink.n, 0);

	::close(fds[1]);
}

namespace {

struct Masks {
	uint8_t keys[KEY_MAX / 8 + 1] = {};
	uint8_t rel[REL_MAX / 8 + 1] = {};
	uint8_t absb[ABS_MAX / 8 + 1] = {};

	static void Set(uint8_t* mask, int bit) { mask[bit / 8] |= 1 << (bit % 8); }
	kanso::DeviceKind Kind() const {
		return kanso::ClassifyDevice(keys, sizeof(keys), rel, sizeof(rel),
			absb, sizeof(absb));
	}
};

}  // namespace

TEST(EvdevClassify, GamepadIsLeftForGames) {
	Masks pad;
	Masks::Set(pad.absb, ABS_X);
	Masks::Set(pad.absb, ABS_Y);
	Masks::Set(pad.keys, BTN_SOUTH);
	EXPECT_EQ(pad.Kind(), kanso::DeviceKind::Other);
	Masks::Set(pad.keys, KEY_POWER);
	EXPECT_EQ(pad.Kind(), kanso::DeviceKind::Other);
}

TEST(EvdevClassify, DesktopDevicesKeepTheirKind) {
	Masks touchpad;
	Masks::Set(touchpad.absb, ABS_X);
	Masks::Set(touchpad.absb, ABS_Y);
	Masks::Set(touchpad.keys, BTN_TOUCH);
	Masks::Set(touchpad.keys, BTN_LEFT);
	EXPECT_EQ(touchpad.Kind(), kanso::DeviceKind::Touchpad);

	Masks mouse;
	Masks::Set(mouse.rel, REL_X);
	Masks::Set(mouse.rel, REL_Y);
	Masks::Set(mouse.keys, BTN_LEFT);
	EXPECT_EQ(mouse.Kind(), kanso::DeviceKind::Mouse);

	Masks power;
	Masks::Set(power.keys, KEY_POWER);
	EXPECT_EQ(power.Kind(), kanso::DeviceKind::Keyboard);
}
