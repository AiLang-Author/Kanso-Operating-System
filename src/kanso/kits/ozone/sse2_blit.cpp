#include "sse2_blit.h"
#include "isa_floor.h"

#include <emmintrin.h>

#include <stdint.h>

namespace {

int64_t
RowOffset(int32_t stride, int32_t row)
{
	return static_cast<int64_t>(stride) * static_cast<int64_t>(row);
}

void
CopyTail(uint8_t* dst, const uint8_t* src, int32_t begin, int32_t end)
{
	int32_t index = begin;
	while (index < end) {
		dst[index] = src[index];
		index += 1;
	}
}

}  // namespace

void
kanso_sse2_copy_rows(uint8_t* dst, int32_t dst_stride, const uint8_t* src,
	int32_t src_stride, int32_t row_bytes, int32_t rows)
{
	if (dst == nullptr || src == nullptr || row_bytes <= 0 || rows <= 0)
		return;

	int32_t row = 0;
	while (row < rows) {
		uint8_t* dst_row = dst + RowOffset(dst_stride, row);
		const uint8_t* src_row = src + RowOffset(src_stride, row);
		int32_t offset = 0;
		while (offset + 16 <= row_bytes) {
			__m128i value = _mm_loadu_si128(
				reinterpret_cast<const __m128i*>(src_row + offset));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(dst_row + offset),
				value);
			offset += 16;
		}
		CopyTail(dst_row, src_row, offset, row_bytes);
		row += 1;
	}
}

void
kanso_sse2_fill_rows(uint8_t* dst, int32_t dst_stride, int32_t row_bytes,
	int32_t rows, uint32_t bgra_pixel)
{
	if (dst == nullptr || row_bytes <= 0 || rows <= 0)
		return;

	__m128i pixel = _mm_set1_epi32(static_cast<int>(bgra_pixel));
	int32_t row = 0;
	while (row < rows) {
		uint8_t* dst_row = dst + RowOffset(dst_stride, row);
		int32_t offset = 0;
		while (offset + 16 <= row_bytes) {
			_mm_storeu_si128(reinterpret_cast<__m128i*>(dst_row + offset),
				pixel);
			offset += 16;
		}
		while (offset < row_bytes) {
			dst_row[offset] = static_cast<uint8_t>(
				bgra_pixel >> ((offset & 3) * 8));
			offset += 1;
		}
		row += 1;
	}
}
