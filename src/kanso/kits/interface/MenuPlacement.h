/*
 * The Deskbar shelf covers the bottom of the screen. A menu clamped to
 * the raw screen frame hides its last entries and its down arrow there.
 */
#ifndef MENU_PLACEMENT_H
#define MENU_PLACEMENT_H


#include <Rect.h>


static const float kMenuShelfMargin = 32.0f;


inline BRect
menu_usable_screen(BRect screen)
{
	if (screen.Height() > kMenuShelfMargin + 48.0f)
		screen.bottom -= kMenuShelfMargin;
	return screen;
}


#endif	// MENU_PLACEMENT_H
