#include "EvdevTranslate.h"

#include <AppDefs.h>

#include <string.h>

static const int64_t kDoubleClickUs = 500000;
static const float kDoubleClickSlop = 5.f;


EvdevTranslator::EvdevTranslator()
	:
	fKeyChars(NULL),
	fKeyCharsUser(NULL),
	fModifiers(0),
	fButtons(0),
	fLastKey(0),
	fRepeat(0),
	fLastWasDown(false),
	fClickTime(0),
	fClickX(0),
	fClickY(0),
	fClickButtons(0),
	fClickCount(0),
	fWhereX(0),
	fWhereY(0)
{
	memset(fStates, 0, sizeof(fStates));
}


void
EvdevTranslator::SetKeyChars(EvdevKeyChars hook, void* user)
{
	fKeyChars = hook;
	fKeyCharsUser = user;
}


void
EvdevTranslator::SetStates(kanso_input_event* event) const
{
	memcpy(event->states, fStates, sizeof(fStates));
}


void
EvdevTranslator::SetKeyBit(uint32_t key, bool down)
{
	if (key >= 128)
		return;
	// BeOS order, as in key_info: key 0 is the top bit of the first byte.
	uint8_t bit = (uint8_t)(0x80u >> (key & 7));
	if (down)
		fStates[key >> 3] |= bit;
	else
		fStates[key >> 3] &= (uint8_t)~bit;
}


static void
blank_event(kanso_input_event* event, uint32_t what, int64_t when,
	uint32_t modifiers)
{
	memset(event, 0, sizeof(*event));
	event->what = what;
	event->when_us = when;
	event->modifiers = modifiers;
	event->raw_char = -1;
}


int
EvdevTranslator::EmitKey(const kanso::InputEvent& event, bool down,
	kanso_input_event* out, int capacity)
{
	if (capacity < 1)
		return 0;

	int count = 0;
	uint32_t previous = fModifiers;
	fModifiers = event.modifiers;
	SetKeyBit(event.kansoKey, down);

	if (fModifiers != previous) {
		if (count < capacity) {
			blank_event(&out[count], B_MODIFIERS_CHANGED, event.timeUs,
				fModifiers);
			out[count].old_modifiers = (int32_t)previous;
			SetStates(&out[count]);
			count++;
		}
	}

	if (count >= capacity)
		return count;

	char bytes[6];
	int32_t raw = -1;
	int length = 0;
	if (fKeyChars != NULL) {
		length = fKeyChars(event.kansoKey, event.modifiers, bytes,
			(int)sizeof(bytes), &raw, fKeyCharsUser);
		if (length < 0)
			length = 0;
		if (length > (int)sizeof(bytes))
			length = (int)sizeof(bytes);
	}

	uint32_t what;
	if (length > 0)
		what = down ? B_KEY_DOWN : B_KEY_UP;
	else
		what = down ? B_UNMAPPED_KEY_DOWN : B_UNMAPPED_KEY_UP;

	int32_t repeat = 0;
	if (down && fLastWasDown && fLastKey == event.kansoKey) {
		fRepeat = fRepeat < 2 ? 2 : fRepeat + 1;
		repeat = fRepeat;
	} else if (down) {
		fRepeat = 1;
	} else {
		fRepeat = 0;
		fLastWasDown = false;
	}
	if (down) {
		fLastKey = event.kansoKey;
		fLastWasDown = true;
	}

	blank_event(&out[count], what, event.timeUs, fModifiers);
	out[count].key = event.kansoKey;
	out[count].raw_char = raw;
	out[count].key_repeat = repeat;
	out[count].bytes_len = (uint8_t)length;
	if (length > 0)
		memcpy(out[count].bytes, bytes, (size_t)length);
	SetStates(&out[count]);
	count++;
	return count;
}


int
EvdevTranslator::EmitMouse(const kanso::InputEvent& event, uint32_t what,
	kanso_input_event* out, int capacity)
{
	if (capacity < 1)
		return 0;
	fWhereX = event.absX;
	fWhereY = event.absY;
	blank_event(&out[0], what, event.timeUs, fModifiers);
	out[0].buttons = (int32_t)event.buttons;
	out[0].delta_x = event.dx;
	out[0].delta_y = event.dy;
	out[0].where_x = event.absX;
	out[0].where_y = event.absY;
	out[0].clicks = what == B_MOUSE_DOWN ? fClickCount : 0;
	SetStates(&out[0]);
	return 1;
}


int
EvdevTranslator::Translate(const kanso::InputEvent& event,
	kanso_input_event* out, int capacity)
{
	if (out == NULL || capacity <= 0)
		return 0;

	switch (event.type) {
		case kanso::InputEvent::KeyDown:
			return EmitKey(event, true, out, capacity);
		case kanso::InputEvent::KeyUp:
			return EmitKey(event, false, out, capacity);
		case kanso::InputEvent::MouseMove:
		case kanso::InputEvent::MouseAbs:
			return EmitMouse(event, B_MOUSE_MOVED, out, capacity);
		case kanso::InputEvent::MouseButton:
		{
			uint32_t previous = fButtons;
			uint32_t next = event.buttons;
			fWhereX = event.absX;
			fWhereY = event.absY;
			int count = 0;
			if ((next & ~previous) != 0) {
				float dx = event.absX - fClickX;
				float dy = event.absY - fClickY;
				bool nearby = dx * dx + dy * dy < kDoubleClickSlop * kDoubleClickSlop;
				if (fClickCount > 0 && next == fClickButtons
					&& event.timeUs - fClickTime < kDoubleClickUs && nearby)
					fClickCount++;
				else
					fClickCount = 1;
				fClickTime = event.timeUs;
				fClickX = event.absX;
				fClickY = event.absY;
				fClickButtons = next;
				count += EmitMouse(event, B_MOUSE_DOWN, out + count,
					capacity - count);
			}
			if ((previous & ~next) != 0 && count < capacity) {
				count += EmitMouse(event, B_MOUSE_UP, out + count,
					capacity - count);
			}
			fButtons = next;
			return count;
		}
		case kanso::InputEvent::Wheel:
		{
			if (capacity < 1)
				return 0;
			blank_event(&out[0], B_MOUSE_WHEEL_CHANGED, event.timeUs,
				fModifiers);
			out[0].buttons = (int32_t)fButtons;
			out[0].where_x = fWhereX;
			out[0].where_y = fWhereY;
			out[0].wheel_x = (float)event.wheelX;
			out[0].wheel_y = (float)event.wheelY;
			SetStates(&out[0]);
			return 1;
		}
	}
	return 0;
}


namespace {

struct DrainAccum {
	EvdevTranslator* translator;
	kanso_input_event* out;
	int capacity;
	int count;
};

void
drain_one(const kanso::InputEvent& event, void* user)
{
	DrainAccum* accum = static_cast<DrainAccum*>(user);
	if (accum->count >= accum->capacity)
		return;
	int wrote = accum->translator->Translate(event, accum->out + accum->count,
		accum->capacity - accum->count);
	accum->count += wrote;
}

}  // namespace


int
EvdevTranslator::Drain(EvdevEventSource* source, kanso_input_event* out,
	int capacity)
{
	if (source == NULL || out == NULL || capacity <= 0)
		return 0;
	DrainAccum accum;
	accum.translator = this;
	accum.out = out;
	accum.capacity = capacity;
	accum.count = 0;
	source->Dispatch(&drain_one, &accum);
	return accum.count;
}
