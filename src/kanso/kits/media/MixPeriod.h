// Sum int16 slots from connection rings into one device period.
// gain is a Q16 fraction: 65536 is unity. Streams that deliver samples
// share that sum, so two full-scale players do not clip. The result
// saturates to int16. A ring with no slot this period contributes silence.
#ifndef KANSO_MIX_PERIOD_H
#define KANSO_MIX_PERIOD_H

#include "ConnectionRing.h"

#include <stdint.h>

namespace kanso {
namespace media {

void mix_add(int16_t* dst, const int16_t* src, uint32_t samples, uint32_t gain);

// channels is the interleave of each slot. A slot larger than one device
// period is split across later periods. A slot that does not fill this
// period contributes what it has; the rest of that ring's period is silence.
status_t mix_period(ConnectionRing** rings, const uint32_t* gains,
	uint32_t count, int16_t* dst, uint32_t frames, uint32_t channels);

}  // namespace media
}  // namespace kanso

#endif
