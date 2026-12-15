#!/bin/sh
# The defaults file fills an empty or placeholder META:PREF_APP and
# leaves a FileTypes signature alone, including across a database rebuild.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../../../.." && pwd)
DATA=$ROOT/src/kanso/data/default-apps
fail() { echo "FAIL: $*" >&2; exit 1; }

[ -f "$DATA" ] || fail "missing $DATA"
grep -q 'application/x-vnd.Kanso-Iceweasel' "$DATA"
grep -q 'application/x-vnd.kanso-mailhound' "$DATA"
grep -q 'application/x-vnd.Kanso-StyledEdit' "$DATA"
grep -q 'application/x-vnd.Kanso-ShowImage' "$DATA"
grep -q 'application/x-vnd.Kanso-MediaPlayer' "$DATA"
grep -q 'application/x-vnd.Kanso-Expander' "$DATA"
if grep -q 'application/pdf' "$DATA"; then
	fail "PDF has no viewer and must not be a default"
fi
if grep -q 'ensure_browser' "$ROOT/scripts/kanso-bootattrs.sh"; then
	fail "bootattrs still hardcodes the browser"
fi
grep -q 'apply_defaults' "$ROOT/scripts/kanso-bootattrs.sh"
grep -q 'application/x-vnd.Be-MAIL' "$ROOT/scripts/kanso-bootattrs.sh"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/bin" "$work/db/text" "$work/db/application" \
	"$work/db/image" "$work/db/audio" "$work/db/message" \
	"$work/new/text" "$work/new/application"

cat >"$work/bin/catattr" <<'EOF'
#!/bin/sh
path=$3
[ -f "$path.pref" ] || exit 1
cat "$path.pref"
EOF
cat >"$work/bin/addattr" <<'EOF'
#!/bin/sh
printf '%s' "$4" >"$5.pref"
EOF
chmod 755 "$work/bin/catattr" "$work/bin/addattr"

touch "$work/db/text/html" "$work/db/text/plain" \
	"$work/db/application/x-vnd.be.url.mailto" \
	"$work/db/application/x-vnd.be.url.https" \
	"$work/db/image/png" "$work/db/image/x-wonderbrush" \
	"$work/db/message/rfc822"
# A FileTypes choice, a placeholder, and a signature this file does not own.
printf '%s' 'application/x-vnd.FileTypes-Choice' >"$work/db/text/plain.pref"
printf '%s' 'application/x-vnd.Be-MAIL' >"$work/db/application/x-vnd.be.url.mailto.pref"
printf '%s' 'application/x.vnd-YellowBites.WonderBrush' >"$work/db/image/x-wonderbrush.pref"
printf '%s' 'application/x-vnd.Be-MAIL' >"$work/db/message/rfc822.pref"

# shellcheck disable=SC1091
KANSO_BOOTATTRS_LIB=1 \
KANSO_CATATTR=$work/bin/catattr \
KANSO_ADDATTR=$work/bin/addattr \
KANSO_DEFAULT_APPS=$DATA \
	. "$ROOT/scripts/kanso-bootattrs.sh"

apply_defaults "$work/db"

pref() { cat "$1.pref"; }
[ "$(pref "$work/db/text/html")" = "application/x-vnd.Kanso-Iceweasel" ] ||
	fail "empty text/html was not set to Iceweasel"
[ "$(pref "$work/db/application/x-vnd.be.url.https")" = "application/x-vnd.Kanso-Iceweasel" ] ||
	fail "https was not set to Iceweasel"
[ "$(pref "$work/db/text/plain")" = "application/x-vnd.FileTypes-Choice" ] ||
	fail "FileTypes choice for text/plain was overwritten"
[ "$(pref "$work/db/application/x-vnd.be.url.mailto")" = "application/x-vnd.kanso-mailhound" ] ||
	fail "Be-MAIL placeholder was not replaced"
[ "$(pref "$work/db/message/rfc822")" = "application/x-vnd.kanso-mailhound" ] ||
	fail "rfc822 placeholder was not replaced"
[ "$(pref "$work/db/image/png")" = "application/x-vnd.Kanso-ShowImage" ] ||
	fail "png was not set to ShowImage"
[ "$(pref "$work/db/audio")" = "application/x-vnd.Kanso-MediaPlayer" ] ||
	fail "audio supertype was not set to MediaPlayer"
[ "$(pref "$work/db/image/x-wonderbrush")" = "application/x.vnd-YellowBites.WonderBrush" ] ||
	fail "a type outside the defaults file was changed"

# A rebuild carries the FileTypes choice, then the defaults file fills
# only what is still empty or a placeholder.
touch "$work/new/text/plain" "$work/new/text/html" \
	"$work/new/application/x-vnd.be.url.mailto"
carry_prefs "$work/db" "$work/new"
[ "$(pref "$work/new/text/plain")" = "application/x-vnd.FileTypes-Choice" ] ||
	fail "rebuild dropped the FileTypes choice"
apply_defaults "$work/new"
[ "$(pref "$work/new/text/plain")" = "application/x-vnd.FileTypes-Choice" ] ||
	fail "defaults replaced the carried FileTypes choice"
[ "$(pref "$work/new/text/html")" = "application/x-vnd.Kanso-Iceweasel" ] ||
	fail "rebuild left text/html empty"
[ "$(pref "$work/new/application/x-vnd.be.url.mailto")" = "application/x-vnd.kanso-mailhound" ] ||
	fail "rebuild kept the Be-MAIL placeholder"

echo PASS
