#!/usr/bin/env bash
# Link probe: links every kit archive (--whole-archive, so every object is
# included) plus libkanso.so into one shared object with -z defs, and counts
# the symbols nobody defines. That count is the project's progress measure.
#
# usage: scripts/link_probe.sh [build_dir] [--update-baseline] [--lane LANE]
#   build_dir           CMake build dir (default: build). Built first.
#   --update-baseline   write the current count to docs/plan/link_baseline.txt
#   --lane LANE         also list the undefined symbols owned by LANE
# Output: per-lane counts, delta vs baseline, and files under
#   <build_dir>/link_probe/: undefined.txt (demangled, with call counts), link.log
# Exit status: 1 if the total rose above the baseline, else 0.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=build
UPDATE=0
LANE=""
while [ $# -gt 0 ]; do
	case "$1" in
		--update-baseline) UPDATE=1 ;;
		--lane) LANE=$2; shift ;;
		*) BUILD=$1 ;;
	esac
	shift
done
case "$BUILD" in /*) ;; *) BUILD="$ROOT/$BUILD" ;; esac

LANES="$ROOT/scripts/link_lanes.tsv"
BASELINE="$ROOT/docs/plan/link_baseline.txt"
OUT="$BUILD/link_probe"
mkdir -p "$OUT"

if [ ! -f "$BUILD/CMakeCache.txt" ]; then
	cmake -S "$ROOT" -B "$BUILD" -DKANSO_BUILD_KITS=ON >/dev/null
fi
cmake --build "$BUILD" -j"$(nproc)" >"$OUT/build.log" 2>&1 || {
	echo "build failed; see $OUT/build.log" >&2
	exit 2
}

# Every static library the Kanso userland is built from (kits, libs/libroot,
# agg, icon, servers, app_server). kanso_hw is not whole-archived with them,
# but input_server and app_server call it, so it is linked afterwards and
# its definitions count. Third-party test deps live under _deps/.
# kanso_netservices2 is left out: it defines BHttpRequest and BHttpResult
# like the services kit in kanso_network, and an app links one or the other.
mapfile -t ARCHIVES < <(find "$BUILD/src/kanso" -name '*.a' -not -path '*/libs/hw/*' \
	-not -path '*/kits/netservices2/*' | sort)
HW_ARCHIVE=$(find "$BUILD/src/kanso/libs/hw" -name 'libkanso_hw.a' -print -quit)
LIBKANSO="$BUILD/src/kanso/libs/libkanso/libkanso.so"
# Plugin bases moved out of kanso_media.a. The probe whole-archives that
# archive, so the shared typeinfo library has to be on the link line.
PLUGIN_SO=""
if [ -f "$BUILD/kanso-lib/libkanso_media_plugin.so" ]; then
	PLUGIN_SO="$BUILD/kanso-lib/libkanso_media_plugin.so"
fi
if [ ${#ARCHIVES[@]} -eq 0 ] || [ ! -f "$LIBKANSO" ]; then
	echo "no kit archives or libkanso.so under $BUILD" >&2
	exit 2
fi

# Kanso pins some symbols to ABI version nodes (B_DEFINE_SYMBOL_VERSION);
# the linker needs those nodes declared. The shared kits use this same script.
VERSCRIPT="$OUT/versions.ver"
bash "$ROOT/scripts/symbol_versions.sh" "$ROOT/src/kanso" >"$VERSCRIPT"

# Third-party libraries the kits link (not Kanso work): ICU, zlib, zstd,
# OpenSSL, FreeType, libdrm, Mesa, libexpat. app_server's font engine calls FT_*.
# kanso_hw calls drmMode* for scanout. libdrm is the only DRM library.
# The OpenGL kit calls egl* and gl*. Those are Mesa, same as libdrm.
# Cortex calls XML_*. Those are libexpat.
EXTRA_LIBS="$(pkg-config --libs icu-uc icu-i18n openssl freetype2 blkid libdrm alsa libcurl egl gl expat 2>/dev/null || true) -lz -lzstd -lm -lcrypt"

set +e
# shellcheck disable=SC2086
g++ -shared -o "$OUT/probe.so" \
	-Wl,-z,defs -Wl,--version-script="$VERSCRIPT" \
	-Wl,--whole-archive "${ARCHIVES[@]}" -Wl,--no-whole-archive \
	${HW_ARCHIVE:+"$HW_ARCHIVE"} \
	${PLUGIN_SO:+"$PLUGIN_SO"} \
	"$LIBKANSO" $EXTRA_LIBS >"$OUT/link.log" 2>&1
set -e

# grep exits 1 when the link is clean. That is the zero-symbol case.
grep -o "undefined reference to \`[^']*'" "$OUT/link.log" \
	| sed -e "s/undefined reference to \`//" -e "s/'\$//" -e 's/(.*//' \
	| sort | uniq -c | awk '{print $2 "\t" $1}' | sort >"$OUT/undefined.txt" || true

other_errors=$(grep -v -E "undefined reference|in function|more undefined references|collect2|ld returned" "$OUT/link.log" | grep -c -E 'error|ld:' || true)

total=$(wc -l <"$OUT/undefined.txt")

# Assign each symbol to the first lane whose regex matches.
awk -F'\t' -v lanesfile="$LANES" '
	BEGIN {
		n = 0
		while ((getline line < lanesfile) > 0) {
			if (line ~ /^#/ || line == "") continue
			split(line, f, "\t"); lane[n] = f[1]; re[n] = f[2]; n++
		}
	}
	{
		owner = "unassigned"
		for (i = 0; i < n; i++) if ($1 ~ re[i]) { owner = lane[i]; break }
		print owner "\t" $1 "\t" $2
	}' "$OUT/undefined.txt" | sort >"$OUT/by_lane.txt"

echo "link probe: $total undefined symbols"
cut -f1 "$OUT/by_lane.txt" | sort | uniq -c | awk '{printf "  %-11s %d\n", $2, $1}'
if [ "$other_errors" -gt 0 ]; then
	echo "  WARNING: $other_errors non-undefined linker errors; see $OUT/link.log"
fi

if [ -n "$LANE" ]; then
	echo "symbols owned by $LANE (symbol, call sites):"
	awk -F'\t' -v l="$LANE" '$1 == l {print "  " $2 "  (" $3 ")"}' "$OUT/by_lane.txt"
fi

status=0
if [ -f "$BASELINE" ]; then
	base=$(grep -oE '^[0-9]+' "$BASELINE" | head -1)
	delta=$((total - base))
	echo "baseline: $base  delta: $delta"
	if [ "$delta" -gt 0 ] && [ "$UPDATE" -eq 0 ]; then
		echo "FAIL: undefined symbols increased above the baseline" >&2
		status=1
	fi
fi
if [ "$UPDATE" -eq 1 ]; then
	{
		echo "$total"
		echo "# Undefined symbols when linking all kits + libkanso with -z defs."
		echo "# Updated by scripts/link_probe.sh --update-baseline on $(date -u +%Y-%m-%d) at $(git -C "$ROOT" rev-parse --short HEAD)."
		cut -f1 "$OUT/by_lane.txt" | sort | uniq -c | awk '{print "# " $2 ": " $1}'
	} >"$BASELINE"
	echo "baseline updated: $total"
fi
exit $status
