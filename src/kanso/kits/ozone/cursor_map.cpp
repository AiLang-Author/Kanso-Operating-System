#include "cursor_map.h"
#include "isa_floor.h"
#include "kanso_ozone.h"

#include <Cursor.h>

int32_t
KansoOzoneNativeCursor(int32_t cursor, bool* known)
{
	int32_t native = B_CURSOR_ID_SYSTEM_DEFAULT;
	bool found = true;

	switch (cursor) {
		case KANSO_OZONE_CURSOR_DEFAULT:
			native = B_CURSOR_ID_SYSTEM_DEFAULT;
			break;
		case KANSO_OZONE_CURSOR_IBEAM:
			native = B_CURSOR_ID_I_BEAM;
			break;
		case KANSO_OZONE_CURSOR_CROSS:
			native = B_CURSOR_ID_CROSS_HAIR;
			break;
		case KANSO_OZONE_CURSOR_HAND:
			native = B_CURSOR_ID_FOLLOW_LINK;
			break;
		case KANSO_OZONE_CURSOR_WAIT:
		case KANSO_OZONE_CURSOR_PROGRESS:
			native = B_CURSOR_ID_PROGRESS;
			break;
		case KANSO_OZONE_CURSOR_HELP:
			native = B_CURSOR_ID_HELP;
			break;
		case KANSO_OZONE_CURSOR_MOVE:
			native = B_CURSOR_ID_MOVE;
			break;
		case KANSO_OZONE_CURSOR_NOT_ALLOWED:
		case KANSO_OZONE_CURSOR_NO_DROP:
			native = B_CURSOR_ID_NOT_ALLOWED;
			break;
		case KANSO_OZONE_CURSOR_GRAB:
			native = B_CURSOR_ID_GRAB;
			break;
		case KANSO_OZONE_CURSOR_GRABBING:
			native = B_CURSOR_ID_GRABBING;
			break;
		case KANSO_OZONE_CURSOR_NORTH_SOUTH:
		case KANSO_OZONE_CURSOR_ROW_RESIZE:
			native = B_CURSOR_ID_RESIZE_NORTH_SOUTH;
			break;
		case KANSO_OZONE_CURSOR_EAST_WEST:
		case KANSO_OZONE_CURSOR_COLUMN_RESIZE:
			native = B_CURSOR_ID_RESIZE_EAST_WEST;
			break;
		case KANSO_OZONE_CURSOR_NORTH:
			native = B_CURSOR_ID_RESIZE_NORTH;
			break;
		case KANSO_OZONE_CURSOR_SOUTH:
			native = B_CURSOR_ID_RESIZE_SOUTH;
			break;
		case KANSO_OZONE_CURSOR_WEST:
			native = B_CURSOR_ID_RESIZE_WEST;
			break;
		case KANSO_OZONE_CURSOR_EAST:
			native = B_CURSOR_ID_RESIZE_EAST;
			break;
		case KANSO_OZONE_CURSOR_NORTH_EAST:
			native = B_CURSOR_ID_RESIZE_NORTH_EAST;
			break;
		case KANSO_OZONE_CURSOR_NORTH_WEST:
			native = B_CURSOR_ID_RESIZE_NORTH_WEST;
			break;
		case KANSO_OZONE_CURSOR_SOUTH_EAST:
			native = B_CURSOR_ID_RESIZE_SOUTH_EAST;
			break;
		case KANSO_OZONE_CURSOR_SOUTH_WEST:
			native = B_CURSOR_ID_RESIZE_SOUTH_WEST;
			break;
		case KANSO_OZONE_CURSOR_NORTH_WEST_SOUTH_EAST:
			native = B_CURSOR_ID_RESIZE_NORTH_WEST_SOUTH_EAST;
			break;
		case KANSO_OZONE_CURSOR_NORTH_EAST_SOUTH_WEST:
			native = B_CURSOR_ID_RESIZE_NORTH_EAST_SOUTH_WEST;
			break;
		case KANSO_OZONE_CURSOR_ZOOM_IN:
			native = B_CURSOR_ID_ZOOM_IN;
			break;
		case KANSO_OZONE_CURSOR_ZOOM_OUT:
			native = B_CURSOR_ID_ZOOM_OUT;
			break;
		case KANSO_OZONE_CURSOR_NONE:
			native = B_CURSOR_ID_NO_CURSOR;
			break;
		case KANSO_OZONE_CURSOR_CONTEXT_MENU:
			native = B_CURSOR_ID_CONTEXT_MENU;
			break;
		case KANSO_OZONE_CURSOR_COPY:
			native = B_CURSOR_ID_COPY;
			break;
		case KANSO_OZONE_CURSOR_VERTICAL_TEXT:
			native = B_CURSOR_ID_I_BEAM_HORIZONTAL;
			break;
		default:
			found = false;
			break;
	}

	if (known != nullptr)
		*known = found;
	return native;
}
