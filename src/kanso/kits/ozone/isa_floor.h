#ifndef KANSO_OZONE_ISA_FLOOR_H
#define KANSO_OZONE_ISA_FLOOR_H

// x86-64 baseline is SSE2. Iceweasel's mozconfig passes -march=x86-64
// -mtune=generic for the same reason. A higher ISA in this library is a
// broken build, not a faster one.

#if !defined(__SSE2__)
#error Kanso ozone requires the SSE2 floor
#endif

#if defined(__SSE3__) || defined(__SSSE3__) || defined(__SSE4_1__) \
	|| defined(__SSE4_2__) || defined(__AVX__) || defined(__AVX2__) \
	|| defined(__AVX512F__)
#error Kanso ozone compiled above the SSE2 floor
#endif

#endif
