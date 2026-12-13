/*
 * Copyright 2026 Sean Collins, 2 Paws Machine and Engineering.
 * All rights reserved. SCSL.
 *
 * Checked narrowing for the LP64 width audit. Counts and sizes stay wide
 * until a real 32-bit (or smaller) store. Each helper writes *out only
 * when the value fits, and returns whether it did; a refused value
 * leaves *out unchanged.
 *
 * Int32FromSize, Int32FromInt64 and Int32FromUint32 narrow counts, so
 * the result is 0..INT32_MAX. Int32FromWide narrows a signed value over
 * the whole int32 range.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <SupportDefs.h>


namespace BPrivate {


inline bool
Int32FromSize(size_t value, int32* out)
{
	if (value > (size_t)INT32_MAX)
		return false;
	*out = (int32)value;
	return true;
}


inline bool
Int32FromInt64(int64 value, int32* out)
{
	if (value < 0 || value > (int64)INT32_MAX)
		return false;
	*out = (int32)value;
	return true;
}


inline bool
Int32FromUint32(uint32 value, int32* out)
{
	if (value > (uint32)INT32_MAX)
		return false;
	*out = (int32)value;
	return true;
}


inline bool
Int32FromWide(int64 value, int32* out)
{
	if (value < (int64)INT32_MIN || value > (int64)INT32_MAX)
		return false;
	*out = (int32)value;
	return true;
}


inline bool
Uint32FromSize(size_t value, uint32* out)
{
	if (value > (size_t)UINT32_MAX)
		return false;
	*out = (uint32)value;
	return true;
}


inline bool
Uint32FromPtrdiff(ptrdiff_t value, uint32* out)
{
	if (value < 0 || (uint64)value > (uint64)UINT32_MAX)
		return false;
	*out = (uint32)value;
	return true;
}


inline bool
Uint16FromSize(size_t value, uint16* out)
{
	if (value > (size_t)UINT16_MAX)
		return false;
	*out = (uint16)value;
	return true;
}


inline bool
Int16FromInt32(int32 value, int16* out)
{
	if (value < (int32)INT16_MIN || value > (int32)INT16_MAX)
		return false;
	*out = (int16)value;
	return true;
}


inline bool
Int8FromInt32(int32 value, int8* out)
{
	if (value < (int32)INT8_MIN || value > (int32)INT8_MAX)
		return false;
	*out = (int8)value;
	return true;
}


// A byte value 0..255, as read from a stream into an int, stored as char.
inline bool
CharFromByte(int value, char* out)
{
	if (value < 0 || value > 255)
		return false;
	*out = (char)(unsigned char)value;
	return true;
}


}	// namespace BPrivate
