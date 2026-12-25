// Write one camera clip through BMediaFile. The picture codec is the
// MJPEG encoder plugin. The container is the demux writer's QuickTime,
// so each frame keeps its timestamp. start_time is the ring's
// CLOCK_MONOTONIC nanoseconds, the clock the audio DeviceClock calls
// real time.
#ifndef CODYCAM_RECORD_CLIP_H
#define CODYCAM_RECORD_CLIP_H

#include <SupportDefs.h>

status_t codycam_record(const char* path, int seconds);
status_t codycam_probe(const char* path);

#endif
