/*
 * Shows a picture of one size in another size. Every pixel gets the average
 * of the area it covers, so text stays readable and even areas stay even.
 */
#ifndef AREA_SCALE_H
#define AREA_SCALE_H


#include <stdint.h>
#include <string.h>

#include <vector>


namespace BPrivate {


// One direction: which source pixels a target pixel covers, and how much.
class AreaScaleAxis {
public:
	struct Span {
		int32_t		first;
		int32_t		count;
		int32_t		weight;		// index of the first one in fWeights
	};

	// 8 bits, so that a color value times a weight fits in 16
	static const int32_t kOne = 1 << 8;

	AreaScaleAxis()
		:
		fFrom(0),
		fTo(0)
	{
	}

	void SetTo(int32_t from, int32_t to)
	{
		if (from == fFrom && to == fTo)
			return;
		fFrom = from;
		fTo = to;
		fSpans.resize(to);
		fWeights.clear();
		for (int32_t i = 0; i < to; i++) {
			// in units of 1 / to source pixels
			int64_t start = (int64_t)i * from;
			int64_t end = start + from;
			Span& span = fSpans[i];
			span.first = (int32_t)(start / to);
			span.count = (int32_t)((end + to - 1) / to) - span.first;
			span.weight = (int32_t)fWeights.size();
			// Rounding the sum instead of each one makes them add up to one.
			int32_t sum = 0;
			for (int32_t k = 0; k < span.count; k++) {
				int64_t until = (int64_t)(span.first + k + 1) * to;
				int64_t covered = (until < end ? until : end) - start;
				int32_t next = (int32_t)((covered * kOne + from / 2) / from);
				fWeights.push_back((uint16_t)(next - sum));
				sum = next;
			}
		}
	}

	int32_t From() const { return fFrom; }
	int32_t To() const { return fTo; }
	const Span& SpanAt(int32_t i) const { return fSpans[i]; }
	const uint16_t* Weights(const Span& span) const
		{ return &fWeights[span.weight]; }

	// The target pixels that change with these source pixels.
	void Affected(int32_t& first, int32_t& last) const
	{
		first = (int32_t)((int64_t)first * fTo / fFrom);
		last = (int32_t)((((int64_t)last + 1) * fTo + fFrom - 1) / fFrom) - 1;
		if (first < 0)
			first = 0;
		if (last > fTo - 1)
			last = fTo - 1;
	}

private:
	int32_t					fFrom;
	int32_t					fTo;
	std::vector<Span>		fSpans;
	std::vector<uint16_t>	fWeights;
};


/*!	Writes the target pixels left..right, top..bottom. \a rowAt returns a
	source row, as 32 bit pixels from source column 0 on. It is asked once for
	each row, from top to bottom.
*/
template<typename RowAt>
void
area_scale(const AreaScaleAxis& h, const AreaScaleAxis& v, RowAt rowAt,
	uint8_t* target, uint32_t targetBPR, int32_t left, int32_t top,
	int32_t right, int32_t bottom)
{
	if (left > right || top > bottom)
		return;
	const int32_t width = right - left + 1;
	// Four 16 bit values in each word, and then two of 32 bits.
	const uint64_t kBytes = 0x00ff00ff00ff00ffULL;
	const uint64_t kByte = 0x000000ff000000ffULL;
	const uint64_t kShorts = 0x0000ffff0000ffffULL;
	const uint64_t kHalf = 0x0000800000008000ULL;
	std::vector<uint64_t> scaled(width);
	std::vector<uint64_t> sums(width * 2);
	std::vector<uint32_t> out(width);
	int32_t scaledRow = -1;

	for (int32_t y = top; y <= bottom; y++) {
		const AreaScaleAxis::Span& rows = v.SpanAt(y);
		const uint16_t* rowWeights = v.Weights(rows);
		memset(&sums[0], 0, width * 2 * sizeof(uint64_t));
		for (int32_t k = 0; k < rows.count; k++) {
			const uint64_t weight = rowWeights[k];
			if (weight == 0)
				continue;
			if (scaledRow != rows.first + k) {
				scaledRow = rows.first + k;
				const uint32_t* source = (const uint32_t*)rowAt(scaledRow);
				for (int32_t x = 0; x < width; x++) {
					const AreaScaleAxis::Span& span = h.SpanAt(left + x);
					const uint16_t* weights = h.Weights(span);
					const uint32_t* from = source + span.first;
					uint64_t sum = 0;
					for (int32_t i = 0; i < span.count; i++) {
						uint64_t pixel = from[i] | 0xff000000u;
						pixel = (pixel | (pixel << 24)) & kBytes;
						sum += pixel * weights[i];
					}
					scaled[x] = sum;
				}
			}
			const uint64_t* from = &scaled[0];
			uint64_t* sum = &sums[0];
			for (int32_t x = 0; x < width; x++) {
				sum[2 * x] += (from[x] & kShorts) * weight;
				sum[2 * x + 1] += ((from[x] >> 16) & kShorts) * weight;
			}
		}
		for (int32_t x = 0; x < width; x++) {
			uint64_t even = ((sums[2 * x] + kHalf) >> 16) & kByte;
			uint64_t odd = ((sums[2 * x + 1] + kHalf) >> 16) & kByte;
			uint64_t pixel = even | (odd << 16);
			out[x] = (uint32_t)(pixel | (pixel >> 24));
		}
		// The screen's memory may be slow, so it is written once.
		memcpy(target + (size_t)y * targetBPR + left * 4, &out[0], width * 4);
	}
}


}	// namespace BPrivate


#endif	// AREA_SCALE_H
