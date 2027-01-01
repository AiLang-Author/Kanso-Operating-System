#!/bin/sh
# kanso-home-setup in both modes, on scratch folders.
# Dev mode (kanso.dev on the command line) links agent state from the home
# into /data and says so; without it no link into /data is made, and links
# a dev boot left are removed while what they point at stays.
set -u
SCRIPT=${1:?kanso-home-setup.sh}
WORK=$(mktemp -d /tmp/kanso-home-setup-test.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
fail() { echo "FAIL: $*"; exit 1; }
pass() { echo "PASS: $*"; }

export KANSO_HOME_DATA=$WORK/data KANSO_HOME_ROOT=$WORK/users
export KANSO_CMDLINE=$WORK/cmdline
# An empty tools dir: the host's /data/kanso/tools cannot turn the switch on.
export KANSO_TOOLS_DIR=$WORK/tools
mkdir -p "$KANSO_TOOLS_DIR"
mkdir -p "$WORK/users/tester" "$WORK/data/tester/.grok" "$WORK/data/tester/.local/state"
echo token >"$WORK/data/tester/.grok/auth.json"
home=$WORK/users/tester

echo "root=/dev/vda rw kanso.dev quiet" >"$KANSO_CMDLINE"
err=$(sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "dev run: $err"
echo "$err" | grep -q "DEV MODE" || fail "dev mode is not announced: $err"
[ -L "$home/.grok" ] || fail "dev mode: no .grok link"
[ "$(cat "$home/.grok/auth.json")" = token ] || fail "dev mode: link does not reach the data"
[ -L "$home/.local/state" ] || fail "dev mode: no .local/state link"
[ -d "$home/.local/share" ] && [ ! -L "$home/.local/share" ] || fail "dev mode: .local/share is not a folder"
pass "dev mode links agent state into /data and says so"

echo "root=/dev/vda rw quiet" >"$KANSO_CMDLINE"
mkdir "$home/.kept"
ln -s /elsewhere "$home/.own-link"
err=$(sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "plain run: $err"
echo "$err" | grep -q "DEV MODE" && fail "plain run claims dev mode: $err"
[ ! -e "$home/.grok" ] && [ ! -L "$home/.grok" ] || fail "plain run kept the .grok link"
[ ! -L "$home/.local/state" ] || fail "plain run kept the .local/state link"
[ "$(cat "$WORK/data/tester/.grok/auth.json")" = token ] || fail "plain run lost the data behind the link"
[ -d "$home/.kept" ] || fail "plain run removed a folder of the home"
[ -L "$home/.own-link" ] || fail "plain run removed a link that is not into /data"
find "$home" -type l -exec readlink {} \; | grep -q "^$WORK/data" && fail "a link into /data is left"
pass "without kanso.dev nothing in the home leads into /data"

# `kanso-dev on`: kanso-accounts (root) leaves a marker named after the
# account. Here the marker's owner stands in for root.
export KANSO_DEV_DIR=$WORK/dev
mkdir -p "$KANSO_DEV_DIR"
echo on >"$KANSO_DEV_DIR/tester"
err=$(KANSO_DEV_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "marker run: $err"
echo "$err" | grep -q "DEV MODE (kanso-dev on)" || fail "the marker is not announced: $err"
[ -L "$home/.grok" ] || fail "marker: no .grok link"
pass "kanso-dev's marker turns dev mode on without kanso.dev"

# A marker not owned by root is the account's own doing: it does not count,
# and the links go again.
err=$(KANSO_DEV_OWNER=0 sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "foreign marker run: $err"
echo "$err" | grep -q "DEV MODE" && fail "a marker root did not make counts: $err"
[ ! -L "$home/.grok" ] || fail "foreign marker kept the .grok link"
mv "$KANSO_DEV_DIR/tester" "$KANSO_DEV_DIR/elsewhere"
ln -s elsewhere "$KANSO_DEV_DIR/tester"
err=$(KANSO_DEV_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "linked marker run: $err"
echo "$err" | grep -q "DEV MODE" && fail "a linked marker counts: $err"
rm "$KANSO_DEV_DIR/tester"
err=$(KANSO_DEV_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "off run: $err"
echo "$err" | grep -q "DEV MODE" && fail "dev mode stays after the marker went: $err"
pass "only root's marker counts; without it dev mode is off"

# `kanso-tools on`: the same kind of marker, a shorter list. .local and
# .local/share stay folders. `go` is a tool tree and is not copied into
# FileTree. A document still is.
mkdir -p "$WORK/data/tester/go" "$WORK/data/tester/Notes"
echo keep >"$WORK/data/tester/go/keep"
echo hi >"$WORK/data/tester/Notes/a"
echo on >"$KANSO_TOOLS_DIR/tester"
err=$(KANSO_TOOLS_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "tools run: $err"
echo "$err" | grep -q "DEV MODE" && fail "tools mode claims dev mode: $err"
echo "$err" | grep -q "command-line tools on" || fail "tools mode is not announced: $err"
echo "$err" | grep -q "outside FileTree" || fail "tools mode does not say what the links do: $err"
[ -L "$home/.grok" ] || fail "tools: no .grok link"
[ -L "$home/.cargo" ] || fail "tools: no .cargo link"
[ -L "$home/go" ] || fail "tools: no go link"
[ "$(cat "$home/go/keep")" = keep ] || fail "tools: go link does not reach the data"
[ -L "$home/.local/bin" ] || fail "tools: no .local/bin link"
[ -L "$home/.local/share/claude" ] || fail "tools: no .local/share/claude link"
[ -d "$home/.local" ] && [ ! -L "$home/.local" ] || fail "tools: .local is not a folder"
[ -d "$home/.local/share" ] && [ ! -L "$home/.local/share" ] || fail "tools: .local/share is not a folder"
[ ! -L "$home/.local/state" ] || fail "tools linked .local/state"
[ -d "$home/Notes" ] && [ ! -L "$home/Notes" ] || fail "tools: a document was not copied into the home"
[ "$(cat "$home/Notes/a")" = hi ] || fail "tools: the document copy is empty"
[ ! -e "$WORK/data/tester/Notes" ] && [ ! -L "$WORK/data/tester/Notes" ] || fail "tools: the document stayed in /data"
[ -f "$WORK/data/tester/go/keep" ] || fail "tools: go was moved out of /data"
pass "kanso-tools links the fixed list and leaves documents in FileTree"

# Dev mode wins when both markers are present: the larger list, including
# .local/state, and no tools-only announcement as the reason.
echo on >"$KANSO_DEV_DIR/tester"
err=$(KANSO_DEV_OWNER=$(id -u) KANSO_TOOLS_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "both run: $err"
echo "$err" | grep -q "DEV MODE (kanso-dev on)" || fail "both markers are not dev mode: $err"
[ -L "$home/.local/state" ] || fail "dev mode with tools on dropped .local/state"
rm "$KANSO_DEV_DIR/tester"
err=$(KANSO_TOOLS_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "tools after dev: $err"
echo "$err" | grep -q "DEV MODE" && fail "dev mode stays after its marker went: $err"
[ ! -L "$home/.local/state" ] || fail "tools kept the dev-only .local/state link"
[ -L "$home/.grok" ] || fail "tools did not put .grok back after dev mode"
pass "dev mode keeps its larger list; tools returns to the fixed list"

# A marker root did not make does not count. Off removes the links and
# leaves the tool data, including go.
err=$(KANSO_TOOLS_OWNER=0 sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "foreign tools run: $err"
echo "$err" | grep -q "command-line tools on" && fail "a tools marker root did not make counts: $err"
[ ! -L "$home/.grok" ] || fail "foreign tools marker kept the .grok link"
echo on >"$KANSO_TOOLS_DIR/tester"
mv "$KANSO_TOOLS_DIR/tester" "$KANSO_TOOLS_DIR/elsewhere"
ln -s elsewhere "$KANSO_TOOLS_DIR/tester"
err=$(KANSO_TOOLS_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "linked tools marker: $err"
echo "$err" | grep -q "command-line tools on" && fail "a linked tools marker counts: $err"
rm "$KANSO_TOOLS_DIR/tester"
err=$(KANSO_TOOLS_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "tools off: $err"
echo "$err" | grep -q "command-line tools on" && fail "tools stays on after the marker went: $err"
[ ! -e "$home/.grok" ] && [ ! -L "$home/.grok" ] || fail "tools off kept the .grok link"
[ ! -L "$home/go" ] || fail "tools off kept the go link"
[ ! -L "$home/.local/bin" ] || fail "tools off kept the .local/bin link"
[ "$(cat "$WORK/data/tester/go/keep")" = keep ] || fail "tools off lost the go tree"
[ "$(cat "$WORK/data/tester/.grok/auth.json")" = token ] || fail "tools off lost the agent data"
find "$home" -type l -exec readlink {} \; | grep -q "^$WORK/data" && fail "a link into /data is left after tools off"
pass "only root's tools marker counts; off removes the links and leaves the data"

# A developer's folders stay in /data, in dev mode and after it. The
# folders every home has still move.
D=$WORK/data/tester
mkdir -p "$D/apps/bin" "$D/My Projects" "$D/Documents"
echo run >"$D/apps/bin/tool"
echo src >"$D/My Projects/a.c"
echo doc >"$D/Documents/letter"
echo loose >"$D/disk.img"
echo on >"$KANSO_DEV_DIR/tester"
for run in first second; do
	err=$(KANSO_DEV_OWNER=$(id -u) sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "keep, $run run: $err"
	[ "$(cat "$D/apps/bin/tool")" = run ] || fail "dev mode moved apps ($run run)"
	[ "$(cat "$D/My Projects/a.c")" = src ] || fail "dev mode moved a folder with a space ($run run)"
	[ -f "$D/disk.img" ] || fail "dev mode moved a loose file ($run run)"
done
[ -L "$home/apps" ] && [ "$(cat "$home/apps/bin/tool")" = run ] || fail "dev mode: no link to apps"
[ "$(grep -c . "$D/.kept-on-data")" = 3 ] || fail "the kept list is wrong: $(cat "$D/.kept-on-data")"
[ "$(cat "$home/Documents/letter")" = doc ] && [ ! -e "$D/Documents" ] || fail "dev mode did not move Documents"
rm "$KANSO_DEV_DIR/tester"
mkdir "$D/Later"
echo new >"$D/Later/b"
err=$(sh "$SCRIPT" tester 2>&1 >/dev/null) || fail "dev off after keep: $err"
[ "$(cat "$D/apps/bin/tool")" = run ] && [ -d "$D/My Projects" ] && [ -f "$D/disk.img" ] || fail "turning dev mode off moved a kept folder"
[ ! -L "$home/apps" ] || fail "dev mode off left the apps link"
[ "$(cat "$home/Later/b")" = new ] && [ ! -e "$D/Later" ] || fail "a new document did not move after dev mode"
pass "dev mode keeps a developer's folders in /data, also after it is off"
