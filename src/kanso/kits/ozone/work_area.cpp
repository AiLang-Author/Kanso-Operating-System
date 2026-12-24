#include "work_area.h"
#include "isa_floor.h"

#include <Deskbar.h>

KansoOzonePixels
KansoOzoneWorkArea(float screen_left, float screen_top, float screen_right,
	float screen_bottom, float bar_left, float bar_top, float bar_right,
	float bar_bottom, int32_t location, bool expanded, bool always_on_top,
	bool auto_raise, bool auto_hide, bool bar_valid)
{
	float left = screen_left;
	float top = screen_top;
	float right = screen_right;
	float bottom = screen_bottom;
	bool bar_ok = bar_valid && !auto_hide && bar_right >= bar_left
		&& bar_bottom >= bar_top;
	if (bar_ok) {
		switch (location) {
			case B_DESKBAR_TOP:
				top = bar_bottom + 2;
				break;
			case B_DESKBAR_BOTTOM:
			case B_DESKBAR_LEFT_BOTTOM:
			case B_DESKBAR_RIGHT_BOTTOM:
				bottom = bar_top - 2;
				break;
			case B_DESKBAR_LEFT_TOP:
				if (!expanded)
					top = bar_bottom + 2;
				else if (!always_on_top && !auto_raise)
					left = bar_right + 2;
				break;
			case B_DESKBAR_RIGHT_TOP:
				if (expanded && !always_on_top && !auto_raise)
					right = bar_left - 2;
				break;
			default:
				break;
		}
	}
	if (right < left || bottom < top) {
		left = screen_left;
		top = screen_top;
		right = screen_right;
		bottom = screen_bottom;
	}
	return KansoOzonePixelsFromEdges(left, top, right, bottom);
}
