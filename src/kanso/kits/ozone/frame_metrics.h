#ifndef KANSO_OZONE_FRAME_METRICS_H
#define KANSO_OZONE_FRAME_METRICS_H

#include "kanso_ozone.h"

#include <stdint.h>

// Pixel rectangle. x and y are the top-left. width and height count pixels.
struct KansoOzonePixels {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
};

struct KansoOzoneInsets {
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
};

// Inclusive edges, the same convention as BRect. A span of N pixels has
// right = left + N - 1.
KansoOzonePixels KansoOzonePixelsFromEdges(float left, float top, float right,
	float bottom);

// Decorator pixels outside the client. Insets are 0 when the decorator
// does not contain the client.
KansoOzoneInsets KansoOzoneFrameInsets(float client_left, float client_top,
	float client_right, float client_bottom, float decor_left, float decor_top,
	float decor_right, float decor_bottom);

// A normal window, including one minimized from normal, reports current.
// Maximized and fullscreen report the saved frame. Returns false when
// that saved frame was never recorded.
bool KansoOzoneRestoredPixels(int32_t state, int32_t before_minimize,
	KansoOzonePixels current, bool has_saved, KansoOzonePixels saved,
	KansoOzonePixels* out);

#endif
