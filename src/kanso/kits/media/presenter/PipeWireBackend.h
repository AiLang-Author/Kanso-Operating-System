// One playback stream and one capture stream. The process callback
// fills the playback buffer from mix_fill. Capture is dropped.
#ifndef KANSO_PIPEWIRE_BACKEND_H
#define KANSO_PIPEWIRE_BACKEND_H

#include <OS.h>

#include <stdint.h>

namespace kanso {
namespace media {

struct PwBackend;

typedef void (*PwFill)(int16_t* frames, uint32_t frameCount, void* cookie);
typedef void (*PwClock)(uint32_t position, uint32_t rate, void* cookie);

status_t pw_backend_open(PwBackend** out, PwFill fill, PwClock clock,
	void* cookie);

void pw_backend_close(PwBackend* backend);

// True once the daemon has closed this connection. PipeWire restarts when
// the device set changes; the caller closes the backend and opens a new one.
bool pw_backend_lost(PwBackend* backend);

void pw_backend_set_active(PwBackend* backend, bool active);

// Microseconds from a sample entering the mix to the device playing it:
// the period just written, PipeWire's resampler, and the graph delay to
// the device. Measured on every playback callback. 0 until the first one.
int64_t pw_output_latency();

}  // namespace media
}  // namespace kanso

#endif
