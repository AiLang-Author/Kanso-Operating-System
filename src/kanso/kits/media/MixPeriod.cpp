#include "MixPeriod.h"

#include <string.h>

namespace kanso {
namespace media {

namespace {

constexpr size_t kMaxSlot = 4096;
constexpr int kCarrySlots = 24;

// One device period can be shorter than a published slot. The rest of the
// slot stays here until the next period. Keyed by the ring and its memfd so
// a reused ConnectionRing does not play the previous mapping.
struct MixCarry {
	ConnectionRing*	ring;
	int				memfd;
	size_t			have;
	size_t			used;
	uint8_t			data[kMaxSlot];
};

MixCarry gCarry[kCarrySlots];

int16_t
sat16(int32_t sample)
{
	if (sample > 32767)
		return 32767;
	if (sample < -32768)
		return -32768;
	return static_cast<int16_t>(sample);
}

void
carry_reset(MixCarry* carry)
{
	carry->ring = nullptr;
	carry->memfd = -1;
	carry->have = 0;
	carry->used = 0;
}

void
carry_keep(ConnectionRing** rings, uint32_t count)
{
	for (int i = 0; i < kCarrySlots; i++) {
		if (gCarry[i].ring == nullptr)
			continue;
		bool live = false;
		for (uint32_t r = 0; r < count; r++) {
			if (rings[r] == gCarry[i].ring && rings[r]->memfd == gCarry[i].memfd) {
				live = true;
				break;
			}
		}
		if (!live)
			carry_reset(&gCarry[i]);
	}
}

MixCarry*
carry_find(ConnectionRing* ring)
{
	MixCarry* freeSlot = nullptr;
	for (int i = 0; i < kCarrySlots; i++) {
		if (gCarry[i].ring == ring && gCarry[i].memfd == ring->memfd)
			return &gCarry[i];
		if (freeSlot == nullptr && gCarry[i].ring == nullptr)
			freeSlot = &gCarry[i];
	}
	if (freeSlot == nullptr)
		freeSlot = &gCarry[0];
	carry_reset(freeSlot);
	freeSlot->ring = ring;
	freeSlot->memfd = ring->memfd;
	return freeSlot;
}

status_t
carry_take(MixCarry* carry, ConnectionRing* ring, uint8_t* dst, size_t need,
	size_t sampleBytes, size_t* got)
{
	size_t filled = 0;
	while (filled < need) {
		if (carry->used < carry->have) {
			size_t n = carry->have - carry->used;
			if (n > need - filled)
				n = need - filled;
			memcpy(dst + filled, carry->data + carry->used, n);
			carry->used += n;
			filled += n;
			if (carry->used >= carry->have) {
				carry->used = 0;
				carry->have = 0;
			}
			continue;
		}
		size_t slot = 0;
		status_t error = ring_consume(ring, carry->data, sizeof(carry->data),
			&slot, 0);
		if (error == B_WOULD_BLOCK)
			break;
		if (error != B_OK)
			return error;
		if (slot == 0 || slot > sizeof(carry->data)
			|| (sampleBytes != 0 && slot % sampleBytes != 0)) {
			carry->have = 0;
			carry->used = 0;
			return B_BAD_DATA;
		}
		carry->have = slot;
		carry->used = 0;
	}
	*got = filled;
	return B_OK;
}

}  // namespace

void
mix_add(int16_t* dst, const int16_t* src, uint32_t samples, uint32_t gain)
{
	if (dst == nullptr || src == nullptr || samples == 0 || gain == 0)
		return;
	for (uint32_t i = 0; i < samples; i++) {
		int64_t scaled = (static_cast<int64_t>(src[i]) * gain) >> 16;
		dst[i] = sat16(static_cast<int32_t>(dst[i]) + static_cast<int32_t>(scaled));
	}
}

status_t
mix_period(ConnectionRing** rings, const uint32_t* gains, uint32_t count,
	int16_t* dst, uint32_t frames, uint32_t channels)
{
	if (dst == nullptr || frames == 0 || channels == 0)
		return B_BAD_VALUE;
	if (count > 0 && (rings == nullptr || gains == nullptr))
		return B_BAD_VALUE;

	uint64_t samples64 = static_cast<uint64_t>(frames) * channels;
	if (samples64 > UINT32_MAX)
		return B_BAD_VALUE;
	size_t need = static_cast<size_t>(samples64) * sizeof(int16_t);
	if (need > kMaxSlot)
		return B_BAD_VALUE;

	memset(dst, 0, need);
	size_t sampleBytes = static_cast<size_t>(channels) * sizeof(int16_t);
	carry_keep(rings, count);
	// Each stream is already near full scale. Adding them in int16, or
	// saturating after every add, flat-tops the mix. Hold the sum in int32
	// and divide by the number of streams that had samples.
	constexpr uint32_t kMaxSamples = kMaxSlot / sizeof(int16_t);
	int32_t acc[kMaxSamples];
	memset(acc, 0, static_cast<size_t>(samples64) * sizeof(int32_t));
	uint32_t voices = 0;
	uint8_t scratch[kMaxSlot];
	for (uint32_t i = 0; i < count; i++) {
		if (rings[i] == nullptr)
			return B_BAD_VALUE;
		MixCarry* carry = carry_find(rings[i]);
		size_t got = 0;
		status_t error = carry_take(carry, rings[i], scratch, need, sampleBytes,
			&got);
		if (error != B_OK)
			return error;
		if (got == 0 || gains[i] == 0)
			continue;
		if (got % sizeof(int16_t) != 0)
			return B_BAD_DATA;
		const int16_t* src = reinterpret_cast<int16_t*>(scratch);
		uint32_t samples = static_cast<uint32_t>(got / sizeof(int16_t));
		uint32_t gain = gains[i];
		for (uint32_t s = 0; s < samples; s++) {
			acc[s] += static_cast<int32_t>(
				(static_cast<int64_t>(src[s]) * gain) >> 16);
		}
		voices++;
	}
	if (voices == 0)
		return B_OK;
	for (uint32_t s = 0; s < static_cast<uint32_t>(samples64); s++)
		dst[s] = sat16(acc[s] / static_cast<int32_t>(voices));
	return B_OK;
}

}  // namespace media
}  // namespace kanso
