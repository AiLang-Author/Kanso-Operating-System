#ifndef KANSO_OZONE_SSE2_BLIT_H
#define KANSO_OZONE_SSE2_BLIT_H

#include <stdint.h>

// Copy and fill BGRA rows. row_bytes is the number of bytes in one row
// that carry pixels. stride is the distance from one row to the next
// and may be larger. The copy uses SSE2 unaligned loads and stores.

void kanso_sse2_copy_rows(uint8_t* dst, int32_t dst_stride,
	const uint8_t* src, int32_t src_stride, int32_t row_bytes, int32_t rows);

void kanso_sse2_fill_rows(uint8_t* dst, int32_t dst_stride, int32_t row_bytes,
	int32_t rows, uint32_t bgra_pixel);

#endif
