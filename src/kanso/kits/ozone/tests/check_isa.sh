#!/bin/sh
# Reject ozone objects that left the x86-64 SSE2 floor.
# Scans only the directory it is given. It does not open libc.
set -eu

dir=${1:-}
if [ -z "$dir" ] || [ ! -d "$dir" ]; then
	echo "usage: check_isa.sh <object-dir>" >&2
	exit 2
fi

objs=$(find "$dir" -type f -name '*.o')
if [ -z "$objs" ]; then
	echo "no objects in $dir" >&2
	exit 1
fi

# AVX encodings start with v. ymm/zmm are AVX/AVX-512 registers.
# The named mnemonics are SSE3 or later, or they are not in the baseline.
banned='(%ymm|%zmm|[[:space:]]v(mov|add|sub|mul|div|xor|or|and|pand|por|pxor|insert|extract|broadcast|perm|blend|mask|gather|scatter|fmadd|fnmadd|cvt|sqrt|max|min|unpck|pack|punpck|psll|psrl|psra|pcmpeq|pcmpgt|pmin|pmax|phadd|phsub|pabs|psign|palign|pshufb|pcmpestri|pcmpistri|aes|pclmul|zero)|[[:space:]](pshufb|phadd[dw]|palignr|crc32|pcmpestri|pcmpistri|popcnt|aesenc|aesdec|aesenclast|aesdeclast|pclmulqdq|lzcnt|tzcnt)([[:space:]]|$))'

fail=0
for obj in $objs; do
	if objdump -d "$obj" | grep -E -n "$banned"; then
		echo "above the SSE2 floor: $obj" >&2
		fail=1
	fi
done

blit=$(find "$dir" -type f -name 'sse2_blit*.o' | head -n 1)
if [ -z "$blit" ]; then
	echo "sse2_blit object is missing" >&2
	exit 1
fi
if ! objdump -d "$blit" | grep -q 'movdqu'; then
	echo "sse2_blit did not emit movdqu" >&2
	exit 1
fi

exit "$fail"
