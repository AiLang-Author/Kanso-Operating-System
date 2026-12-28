#!/bin/sh
# FtProbe: the switch works on a running process, slow requests get a line
# with the program name, and the report lists clients. Builds nothing:
# the first argument is the compiled ftprobe_check.
set -u
BIN=${1:?ftprobe_check binary}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

: >"$WORK/switch"
OUT=$(KANSO_FTPROBE="$WORK/switch" KANSO_FTPROBE_LOG="$WORK/log" "$BIN") || fail "run: $OUT"
LOG="$WORK/log"
[ -f "$LOG" ] || fail "no log"
NAME=$(basename "$BIN" | cut -c1-15)

echo "$OUT" | grep -q "ftprobe: on=1" || fail "on at start: $OUT"
echo "$OUT" | grep -q "ftprobe: after remove=2" || fail "off after the switch is removed: $OUT"
echo "$OUT" | grep -q "ftprobe: after create=1" || fail "on again after the switch is made: $OUT"

grep -q "^slow us=25000 pid=[0-9]* $NAME req=STATATTR 15 BEOS:ICON$" "$LOG" \
    || fail "slow socket line: $(grep '^slow' "$LOG")"
grep -q "^slow us=30000 pid=[0-9]* $NAME op=k1 node=77$" "$LOG" \
    || fail "slow kernel line: $(grep '^slow' "$LOG")"
grep -q "req=RESOLVE" "$LOG" && fail "a fast request got a slow line"
grep -q "STAT 9" "$LOG" && fail "a request while off was logged"
grep -q "| RESOLVE n=1 .* max=" "$LOG" || fail "verb counts with max: $(head -1 "$LOG")"
grep -q "|| pid=[0-9]* $NAME n=2 " "$LOG" || fail "client by name: $(head -1 "$LOG")"
grep -q "|| pid=1 " "$LOG" || fail "second client: $(head -1 "$LOG")"
MODE=$(stat -c %a "$LOG")
[ "$MODE" = 600 ] || fail "log mode $MODE"
echo "PASS: ftprobe switch, slow lines, clients, log mode"
