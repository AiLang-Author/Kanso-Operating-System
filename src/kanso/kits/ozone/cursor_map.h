#ifndef KANSO_OZONE_CURSOR_MAP_H
#define KANSO_OZONE_CURSOR_MAP_H

#include <stdint.h>

// Maps a kanso_ozone_cursor value to a BCursorID. known is false when
// the value is not one of those cursors.
int32_t KansoOzoneNativeCursor(int32_t cursor, bool* known);

#endif
