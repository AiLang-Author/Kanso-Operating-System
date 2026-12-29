/*
 * Kanso game sound utility — sample size helpers, ramping, clamping.
 * No media kit dependencies.
 */
#ifndef _GS_UTILITY_H
#define _GS_UTILITY_H

#include <GameSoundDefs.h>
#include <SupportDefs.h>

#include <algorithm>


struct _gs_ramp {
	float*		value;
	float		target;
	float		step;
	bigtime_t	duration;
};


template<typename T, int32 lo, int32 hi>
static inline T
clamp(float v)
{
	if (v < (float)lo) return (T)lo;
	if (v > (float)hi) return (T)hi;
	return (T)v;
}


static inline size_t
get_sample_size(uint32 format)
{
	switch (format) {
		case gs_audio_format::B_GS_U8:  return 1;
		case gs_audio_format::B_GS_S16: return 2;
		case gs_audio_format::B_GS_S32: return 4;
		case gs_audio_format::B_GS_F:   return 4;
	}
	return 2;
}


static inline _gs_ramp*
InitRamp(float* value, float target, float frameRate, bigtime_t duration)
{
	_gs_ramp* ramp = new _gs_ramp;
	ramp->value = value;
	ramp->target = target;
	ramp->duration = duration;

	float frames = (float)(duration / 1000000.0) * frameRate;
	if (frames < 1.0f)
		frames = 1.0f;
	ramp->step = (target - *value) / frames;
	return ramp;
}


static inline bool
ChangeRamp(_gs_ramp* ramp)
{
	*(ramp->value) += ramp->step;

	if (ramp->step > 0.0f) {
		if (*(ramp->value) >= ramp->target) {
			*(ramp->value) = ramp->target;
			return true;
		}
	} else {
		if (*(ramp->value) <= ramp->target) {
			*(ramp->value) = ramp->target;
			return true;
		}
	}
	return false;
}


#endif
