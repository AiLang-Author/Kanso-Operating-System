#include "frame_metrics.h"
#include "isa_floor.h"

namespace {

int32_t
Span(float first, float last)
{
	int32_t span = int32_t(last - first) + 1;
	if (span < 0)
		return 0;
	return span;
}

int32_t
Gap(float inner, float outer)
{
	int32_t gap = int32_t(inner - outer);
	if (gap < 0)
		return 0;
	return gap;
}

bool
Contains(float outer_left, float outer_top, float outer_right,
	float outer_bottom, float inner_left, float inner_top, float inner_right,
	float inner_bottom)
{
	if (outer_right < outer_left || outer_bottom < outer_top)
		return false;
	if (outer_left > inner_left || outer_top > inner_top)
		return false;
	if (outer_right < inner_right || outer_bottom < inner_bottom)
		return false;
	return true;
}

}  // namespace

KansoOzonePixels
KansoOzonePixelsFromEdges(float left, float top, float right, float bottom)
{
	KansoOzonePixels pixels;
	pixels.x = int32_t(left);
	pixels.y = int32_t(top);
	pixels.width = Span(left, right);
	pixels.height = Span(top, bottom);
	return pixels;
}

KansoOzoneInsets
KansoOzoneFrameInsets(float client_left, float client_top, float client_right,
	float client_bottom, float decor_left, float decor_top, float decor_right,
	float decor_bottom)
{
	KansoOzoneInsets insets;
	insets.left = 0;
	insets.top = 0;
	insets.right = 0;
	insets.bottom = 0;
	if (!Contains(decor_left, decor_top, decor_right, decor_bottom,
			client_left, client_top, client_right, client_bottom))
		return insets;
	insets.left = Gap(client_left, decor_left);
	insets.top = Gap(client_top, decor_top);
	insets.right = Gap(decor_right, client_right);
	insets.bottom = Gap(decor_bottom, client_bottom);
	return insets;
}

bool
KansoOzoneRestoredPixels(int32_t state, int32_t before_minimize,
	KansoOzonePixels current, bool has_saved, KansoOzonePixels saved,
	KansoOzonePixels* out)
{
	if (out == nullptr)
		return false;
	int32_t visible = state;
	if (state == KANSO_OZONE_STATE_MINIMIZED)
		visible = before_minimize;
	if (visible == KANSO_OZONE_STATE_NORMAL) {
		*out = current;
		return true;
	}
	if (!has_saved)
		return false;
	*out = saved;
	return true;
}
