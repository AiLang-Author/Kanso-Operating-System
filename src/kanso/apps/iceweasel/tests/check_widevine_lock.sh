#!/bin/sh
# DO NOT EDIT to make a change pass. See ../WIDEVINE_LOCKED.md.
set -eu
P=$(CDPATH= cd -- "$(dirname "$0")/../patches" && pwd)
fail() { echo "FAIL: $*. Read WIDEVINE_LOCKED.md" >&2; exit 1; }
F=0010-widevine-noexec-LOCKED.patch
WANT=90567b4580260f53e2411f688394d1c04b967b3e98eea5e888ed039bbdd84454
grep -A8 "'legacy_constructor': 'nsAppShellConstructor'" "$P/0001-kanso-widget.patch" \
	| grep -q "^+ *'processes': ProcessSelector.ALLOW_IN_GPU_RDD_VR_SOCKET_UTILITY_AND_GMPLUGIN_PROCESS," \
	|| fail "nsAppShell is not allowed in plugin processes"
grep -qx "$F" "$P/series" || fail "$F is not in the series"
[ -f "$P/$F" ] || fail "$F is missing"
[ "$(sha256sum "$P/$F" | cut -d' ' -f1)" = "$WANT" ] || fail "$F was changed"
echo PASS
