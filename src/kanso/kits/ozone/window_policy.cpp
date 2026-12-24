#include "window_policy.h"
#include "isa_floor.h"

#include <View.h>
#include <Window.h>

KansoOzoneWindowPolicy
KansoOzonePolicyFor(int32_t kind, int borderless, int always_on_top)
{
	KansoOzoneWindowPolicy policy;
	policy.look = B_TITLED_WINDOW_LOOK;
	policy.feel = B_NORMAL_WINDOW_FEEL;
	policy.flags = B_ASYNCHRONOUS_CONTROLS;

	if (kind == KANSO_OZONE_WINDOW_POPUP) {
		policy.look = B_NO_BORDER_WINDOW_LOOK;
		policy.feel = B_FLOATING_APP_WINDOW_FEEL;
		policy.flags = B_AVOID_FOCUS
			| B_NO_WORKSPACE_ACTIVATION
			| B_NOT_ANCHORED_ON_ACTIVATE
			| B_NOT_MOVABLE
			| B_NOT_RESIZABLE
			| B_NOT_ZOOMABLE
			| B_NOT_MINIMIZABLE;
		return policy;
	}

	if (kind == KANSO_OZONE_WINDOW_DIALOG) {
		policy.look = B_TITLED_WINDOW_LOOK;
		policy.feel = B_NORMAL_WINDOW_FEEL;
		policy.flags = B_ASYNCHRONOUS_CONTROLS
			| B_NOT_ZOOMABLE
			| B_NOT_MINIMIZABLE;
		return policy;
	}

	if (kind == KANSO_OZONE_WINDOW_INVISIBLE) {
		policy.look = B_NO_BORDER_WINDOW_LOOK;
		policy.feel = B_NORMAL_WINDOW_FEEL;
		policy.flags = B_AVOID_FOCUS
			| B_NO_WORKSPACE_ACTIVATION
			| B_NOT_MOVABLE
			| B_NOT_RESIZABLE
			| B_NOT_ZOOMABLE
			| B_NOT_MINIMIZABLE;
		return policy;
	}

	if (borderless)
		policy.look = B_NO_BORDER_WINDOW_LOOK;
	if (always_on_top)
		policy.feel = B_FLOATING_ALL_WINDOW_FEEL;
	return policy;
}

bool
KansoOzonePasteChord(int32_t modifiers, int32_t raw_char, const char* bytes,
	int32_t byte_count)
{
	bool command = (modifiers & B_COMMAND_KEY) != 0;
	bool control = (modifiers & B_CONTROL_KEY) != 0;
	if (!command && !control)
		return false;
	if (raw_char == 'v' || raw_char == 'V')
		return true;
	if (bytes == nullptr || byte_count != 1)
		return false;
	return bytes[0] == 'v' || bytes[0] == 'V';
}

bool
KansoOzoneDeliverPointer(uint32_t transit, int32_t buttons, bool capture)
{
	if (transit == B_OUTSIDE_VIEW && buttons == 0 && !capture)
		return false;
	return true;
}
