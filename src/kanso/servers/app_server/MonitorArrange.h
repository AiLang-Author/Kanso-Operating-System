/*
 * Where the monitors stand next to each other. app_server and Screen
 * settings both use this, so that a layout looks the same in both.
 */
#ifndef MONITOR_ARRANGE_H
#define MONITOR_ARRANGE_H


#include <stdint.h>

#include <algorithm>


struct MonitorRect {
	int32_t	x;
	int32_t	y;
	int32_t	width;
	int32_t	height;

	bool Overlaps(const MonitorRect& other) const
	{
		return x < other.x + other.width && other.x < x + width
			&& y < other.y + other.height && other.y < y + height;
	}
};


namespace BPrivate {


// How much of an edge two neighbours share at least, for the pointer.
static const int32_t kMonitorSharedEdge = 64;
static const int kMaxMonitors = 32;


static inline int32_t
monitor_clamp(int32_t value, int32_t low, int32_t high)
{
	return value < low ? low : value > high ? high : value;
}


// The place along a shared edge. Within align of each other, the near or
// the far ends are made even.
static inline int32_t
monitor_slide(int32_t at, int32_t length, int32_t other, int32_t otherLength,
	int32_t align)
{
	int32_t near = other - at;
	int32_t far = other + otherLength - (at + length);
	int32_t nearSize = near < 0 ? -near : near;
	int32_t farSize = far < 0 ? -far : far;
	if (nearSize <= align && nearSize <= farSize)
		return other;
	if (farSize <= align)
		return at + far;
	return monitor_clamp(at, other - length + kMonitorSharedEdge,
		other + otherLength - kMonitorSharedEdge);
}


/*!	Moves the monitors as little as possible so that none overlap and each
	touches another one, then puts the top left corner of them all at 0,0.
	\a last is the one that gives way, or -1.
*/
static inline void
arrange_monitors(MonitorRect* monitors, int count, int last = -1,
	int32_t align = 0)
{
	if (count < 1 || count > kMaxMonitors)
		return;

	bool placed[kMaxMonitors] = {};
	placed[last == 0 && count > 1 ? 1 : 0] = true;

	for (int done = 1; done < count; done++) {
		int best = -1;
		int64_t bestDistance = 0;
		MonitorRect bestRect = {};

		for (int i = 0; i < count; i++) {
			if (placed[i] || (i == last && done < count - 1))
				continue;
			const MonitorRect& from = monitors[i];
			for (int j = 0; j < count; j++) {
				if (!placed[j])
					continue;
				const MonitorRect& to = monitors[j];
				for (int side = 0; side < 4; side++) {
					MonitorRect rect = from;
					if (side < 2) {
						rect.x = side == 0 ? to.x - from.width
							: to.x + to.width;
						rect.y = monitor_slide(from.y, from.height, to.y,
							to.height, align);
					} else {
						rect.y = side == 2 ? to.y - from.height
							: to.y + to.height;
						rect.x = monitor_slide(from.x, from.width, to.x,
							to.width, align);
					}

					bool free = true;
					for (int k = 0; k < count && free; k++)
						free = !placed[k] || !rect.Overlaps(monitors[k]);
					if (!free)
						continue;

					int64_t dx = (int64_t)rect.x - from.x;
					int64_t dy = (int64_t)rect.y - from.y;
					int64_t distance = dx * dx + dy * dy;
					if (best < 0 || distance < bestDistance) {
						best = i;
						bestDistance = distance;
						bestRect = rect;
					}
				}
			}
		}

		// The outermost monitor always has a free side.
		if (best < 0)
			return;
		monitors[best] = bestRect;
		placed[best] = true;
	}

	int32_t left = monitors[0].x;
	int32_t top = monitors[0].y;
	for (int i = 1; i < count; i++) {
		if (monitors[i].x < left)
			left = monitors[i].x;
		if (monitors[i].y < top)
			top = monitors[i].y;
	}
	for (int i = 0; i < count; i++) {
		monitors[i].x -= left;
		monitors[i].y -= top;
	}
}


/*!	Pixels per inch, or 0 when the monitor does not say or cannot be right.
	Projectors and some televisions report their shape instead of a size.
*/
inline float
monitor_density(int32_t width, int32_t height, float widthMM, float heightMM)
{
	if (widthMM < 100 || heightMM < 60 || (widthMM == 160
			&& (heightMM == 90 || heightMM == 100)))
		return 0;
	float across = width * 25.4f / widthMM;
	float down = height * 25.4f / heightMM;
	if (across < 40 || across > 400 || across > down * 1.3f
		|| down > across * 1.3f)
		return 0;
	return (across + down) / 2;
}


/*!	How much larger the desktop on each monitor has to be than its pixels, so
	that text and icons have one size on all of them. A monitor as dense as
	\a reference keeps its pixels, and so does one of unknown density. When
	\a reference is 0 it becomes the density of the densest monitor.
	\a sizes is what the user wants on top, 1 for the same as on the others. It
	changes that monitor only.
*/
inline void
monitor_scales(const float* densities, const float* sizes, int32_t count,
	float& reference, float* scales)
{
	const float kLeast = 0.5f;
	const float kMost = 2.5f;
	const float kSame = 1.1f;
	const float kNearOne = 1.05f;

	if (reference == 0) {
		for (int32_t i = 0; i < count; i++)
			reference = std::max(reference, densities[i]);
	}

	for (int32_t i = 0; i < count; i++) {
		float scale = densities[i] > 0 && reference > 0
			? reference / densities[i] : 1;
		// Too little to see, but it would cost sharpness.
		if (scale < kSame && scale > 1 / kSame)
			scale = 1;
		scale /= sizes[i];
		// The user's size can undo the scaling, all but a few pixels.
		if (scale < kNearOne && scale > 1 / kNearOne)
			scale = 1;
		scales[i] = std::min(std::max(scale, kLeast), kMost);
	}
}


}	// namespace BPrivate


#endif	// MONITOR_ARRANGE_H
