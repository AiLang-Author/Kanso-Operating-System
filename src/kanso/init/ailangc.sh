#!/bin/sh
# Run the AILang compiler with Kanso's library overrides.
#
# usage: ailangc.sh <ailang.x> <compiler args...>
#
# Builds a private Librarys tree: symlinks to the compiler's own Librarys,
# with each file in ailang-lib/ replacing the upstream one. Today that is
# Library.Hash, which uses the SSE4.2 crc32 instruction upstream. Kanso's
# PID 1 stays at SSE2: the Phenom II also has SSE3 and SSE4a, and the
# compiler's default -march is native CPUID. Import.* stays cwd-relative,
# so callers still cd into src/kanso/init.
#
# The compiler must be AILang cf417014 or later (ailang.x of 2026-12-17).
# Before it, NumberToString returned a pointer inside its 24-byte block:
# every call leaked the block, and freeing the result corrupted the heap.
# FileTree frees those strings, so an older compiler builds a broken init.
set -eu
COMPILER=$1
shift
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
UPSTREAM=$(CDPATH= cd -- "$(dirname -- "$COMPILER")" && pwd)/Librarys
LIB=$(mktemp -d "${TMPDIR:-/tmp}/kanso-ailang-lib.XXXXXX")
trap 'rm -rf "$LIB"' EXIT INT TERM
cp -rs "$UPSTREAM/." "$LIB/"
for f in "$HERE"/ailang-lib/*.ailang; do
	rm -f "$LIB/${f##*/}"
	cp "$f" "$LIB/${f##*/}"
done
march=
shake=
for arg in "$@"; do
	case $arg in
	-march=*) march=set ;;
	-TS) shake=set ;;
	esac
done
if [ -z "$march" ]; then
	set -- -march=sse2 "$@"
fi
# Tree-shake: a program carries only the library functions it reaches.
if [ -z "$shake" ]; then
	set -- -TS "$@"
fi
AILANG_LIB_PATH=$LIB "$COMPILER" "$@"
