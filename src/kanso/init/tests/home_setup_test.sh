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
