#ifndef KANSO_DEMUX_PLAYLIST_H
#define KANSO_DEMUX_PLAYLIST_H

#include <DataIO.h>
#include <SupportDefs.h>

// A local HLS playlist becomes one byte stream: the init map, if any,
// then each segment. The caller owns the result. A file that is not a
// playlist returns NULL and leaves *error as B_OK.
BPositionIO* kanso_open_playlist(BPositionIO* source, const char* path,
	status_t* error);

#endif
