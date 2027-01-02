/*
 * The monitors app_server shows: where each stands and how large its
 * picture is. The Screen panel and Settings both use this.
 */
#ifndef MONITOR_LAYOUT_H
#define MONITOR_LAYOUT_H


#include <vector>

#include <Rect.h>
#include <String.h>


struct MonitorInfo {
	BString	id;
	BString	label;
	BRect	frame;		// on the desktop, zoomed
	int32	width = 0;	// what the monitor itself shows
	int32	height = 0;
	float	zoom = 1;
};


// Asks app_server. Works from any thread. Empty when it does not answer.
std::vector<MonitorInfo> get_monitors();

// Only the places and the zoom are used. app_server closes gaps and makes
// room, so ask again for what came of it.
status_t set_monitors(const std::vector<MonitorInfo>& monitors);


#endif	// MONITOR_LAYOUT_H
