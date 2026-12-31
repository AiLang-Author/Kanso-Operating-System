#include <File.h>
#include <string.h>

#include "TrackReader.h"

namespace BPrivate {

BTrackReader::BTrackReader(BFile*, const media_raw_audio_format&) {}
BTrackReader::BTrackReader(BMediaTrack*, const media_raw_audio_format&) {}
BTrackReader::~BTrackReader() {}
status_t BTrackReader::InitCheck() { return B_ERROR; }
int32 BTrackReader::FrameSize() { return 0; }
int64 BTrackReader::CountFrames() { return 0; }
media_raw_audio_format const& BTrackReader::Format() const { return fFormat; }
status_t BTrackReader::SeekToFrame(int64*) { return B_ERROR; }
status_t BTrackReader::ReadFrames(void*, int32) { return B_ERROR; }
BMediaTrack* BTrackReader::Track() { return NULL; }

}
