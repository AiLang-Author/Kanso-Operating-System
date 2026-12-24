#ifndef KANSO_OZONE_WINDOW_POLICY_H
#define KANSO_OZONE_WINDOW_POLICY_H

#include "kanso_ozone.h"

#include <stdint.h>

// Look, feel, and flags for a BWindow. The numbers match
// widget/kanso nsWindow::Create in the Iceweasel patch.

struct KansoOzoneWindowPolicy {
	int32_t look;
	int32_t feel;
	uint32_t flags;
};

KansoOzoneWindowPolicy KansoOzonePolicyFor(int32_t kind, int borderless,
	int always_on_top);

// Command-V or Control-V. That chord is the user paste the jail allows.
bool KansoOzonePasteChord(int32_t modifiers, int32_t raw_char,
	const char* bytes, int32_t byte_count);

// A move outside the view with no buttons is delivered only while this
// window holds pointer capture. Other transits are delivered.
bool KansoOzoneDeliverPointer(uint32_t transit, int32_t buttons, bool capture);

#endif
