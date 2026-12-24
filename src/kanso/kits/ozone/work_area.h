#ifndef KANSO_OZONE_WORK_AREA_H
#define KANSO_OZONE_WORK_AREA_H

#include "frame_metrics.h"

#include <stdint.h>

// Screen minus the deskbar, in pixels. The cut matches BWindow::Zoom:
// two pixels of gap, no cut when the bar auto-hides, and a vertical bar
// only when it is expanded and neither always-on-top nor auto-raise.
// location is a deskbar_location value. An invalid bar leaves the screen
// unchanged. A cut that inverts the rectangle also leaves it unchanged.
KansoOzonePixels KansoOzoneWorkArea(float screen_left, float screen_top,
	float screen_right, float screen_bottom, float bar_left, float bar_top,
	float bar_right, float bar_bottom, int32_t location, bool expanded,
	bool always_on_top, bool auto_raise, bool auto_hide, bool bar_valid);

#endif
