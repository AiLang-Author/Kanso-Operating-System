#!/bin/sh
# Lanes 2, 5 and 6 on this machine: signal order, the settings helper,
# the power file tests, a power node, and a bluetooth bond node.
# Nothing here boots a guest. Postgres is a temporary cluster.
set -eu
# File-mode power tests must not see the node switch.
unset KANSO_POWER_NODES KANSO_BOND_NODES
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../../.." && pwd)
INIT=$ROOT/src/kanso/init
AILANG=${AILANG:-/home/bob/Ailang-Self-Hosting-/ailang.x}
PG=/usr/lib/postgresql/16/bin
T=$(mktemp -d)
fail=0
pgpid=
ppid=
trap 'stop_serve; if [ -n "$pgpid" ]; then kill "$pgpid" 2>/dev/null || true; wait "$pgpid" 2>/dev/null || true; fi; rm -rf "${T:?}"' EXIT

say() { printf '%s\n' "$*"; }
bad() { say "FAIL: $*"; fail=1; }

# unshare blocks SIGTERM while it waits for --kill-child. Stop the service
# itself, then the unshare process.
stop_serve() {
	if [ -z "${ppid:-}" ]; then
		return 0
	fi
	child=$(ps -o pid= --ppid "$ppid" 2>/dev/null || true)
	if [ -n "$child" ]; then
		kill -9 $child 2>/dev/null || true
	fi
	kill -9 "$ppid" 2>/dev/null || true
	wait "$ppid" 2>/dev/null || true
	ppid=
}

# --- signal order -----------------------------------------------------------
g++ -std=c++17 -Wall -Wextra -Werror -Wno-multichar \
	-I "$ROOT/src/kanso/libs/include/flat" \
	-I "$ROOT/src/kanso/libs/include" \
	"$ROOT/src/kanso/kits/network/tests/signal_order_test.cpp" \
	-o "$T/signal_order_test"
"$T/signal_order_test"

# --- settings helper --------------------------------------------------------
# Import.* is relative to the working directory, not to the source path.
( cd "$INIT" && ./ailangc.sh "$AILANG" KansoSettings.ailang -o "$T/kanso-settings" ) \
	>/tmp/kanso-settings-build.log \
	|| { say "helper compile failed; see /tmp/kanso-settings-build.log"; exit 1; }
chmod 755 "$T/kanso-settings"

printf 'get\nsystem\npower\nprofile\n' | "$T/kanso-settings" >"$T/notroot.out" 2>"$T/notroot.err" || true
printf 'error\nnot root\n' >"$T/expect"
cmp -s "$T/notroot.out" "$T/expect" \
	|| bad "uid 1000 was not refused: $(od -An -tx1 "$T/notroot.out")"

"$PG/initdb" -D "$T/data" --username=bob --auth=trust >/tmp/kanso-lane-initdb.log
mkdir -p "$T/sock"
"$PG/postgres" -D "$T/data" -k "$T/sock" -p 5433 -c listen_addresses= \
	>"$T/pg.log" 2>&1 &
pgpid=$!
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	"$PG/pg_isready" -h "$T/sock" -p 5433 >/dev/null 2>&1 && break
	sleep 0.2
done
"$PG/pg_isready" -h "$T/sock" -p 5433 >/dev/null

export KANSO_PG_HOST=$T/sock
export KANSO_PG_PORT=5433
export KANSO_PG_DB=kanso
export KANSO_SETTINGS_BIN=$T/kanso-settings
PSQL="$PG/psql -h $T/sock -p 5433"

$PSQL -d postgres -v ON_ERROR_STOP=1 <<'SQL' >/tmp/kanso-lane-roles.log
CREATE ROLE display_server LOGIN;
CREATE ROLE ailang_system_role NOLOGIN;
GRANT ailang_system_role TO display_server;
CREATE ROLE app_user NOLOGIN;
CREATE ROLE ada_user LOGIN;
CREATE ROLE bea_user LOGIN;
GRANT app_user TO ada_user;
GRANT app_user TO bea_user;
CREATE DATABASE kanso OWNER bob;
SQL
$PSQL -d kanso -v ON_ERROR_STOP=1 <<'SQL' >/tmp/kanso-lane-grant.log
GRANT CREATE ON SCHEMA public TO ailang_system_role;
GRANT CREATE ON SCHEMA public TO bob;
SQL

run_root() {
	# The helper refuses every uid but 0. A user namespace makes this
	# process uid 0 without touching the real root account.
	unshare --user --map-root-user "$@"
}

helper() {
	run_root "$T/kanso-settings"
}

printf 'get\nsystem\npower\nmissing\n' | helper >"$T/out" 2>"$T/h.err" || bad "missing get exited $?"
printf 'none\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" || bad "missing get: $(od -An -tx1 "$T/out")"

payload=$(printf 'hello\n"quoted"\\\tmore')
len=$(printf '%s' "$payload" | wc -c | tr -d ' ')
req=$(mktemp)
{
	printf 'put\nsystem\npower\nprofile\n0\nraw\n%s\n' "$len"
	printf '%s' "$payload"
} >"$req"
helper <"$req" >"$T/out" 2>"$T/h.err" || bad "put exited $?"
printf 'ok\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" || bad "put: $(od -An -tx1 "$T/out")"

out=$(printf 'get\nsystem\npower\nprofile\n' | helper 2>"$T/h.err") || bad "get exited $?"
python3 - "$payload" "$out" <<'PY' || bad "get did not return the value"
import sys
want = sys.argv[1].encode()
got = sys.argv[2].encode()
head, _, rest = got.partition(b"\n")
assert head == b"value", got
n, _, body = rest.partition(b"\n")
assert int(n) == len(want) and body == want, (n, body, want)
PY

# 16 KB, including a newline and a NUL.
python3 - <<PY >"$req"
import sys
body = b"A" * 100 + b"\n" + b"\x00" + b"B" * (16384 - 102)
sys.stdout.buffer.write(b"put\nsystem\npower\nwide\n1\nraw\n16384\n" + body)
open("$T/wide.bin", "wb").write(body)
PY
helper <"$req" >"$T/wide-put.out" 2>"$T/h.err" || bad "16KB put exited $?"
printf 'ok\n' >"$T/expect"
cmp -s "$T/wide-put.out" "$T/expect" || bad "16KB put"
printf 'get\nsystem\npower\nwide\n' | helper >"$T/wide-get.out" 2>"$T/h.err" || bad "16KB get"
python3 - "$T/wide-get.out" "$T/wide.bin" <<'PY' || bad "16KB get mismatch"
import sys
got = open(sys.argv[1], "rb").read()
head, _, rest = got.partition(b"\n")
n, _, body = rest.partition(b"\n")
want = open(sys.argv[2], "rb").read()
assert head == b"value" and int(n) == 16384 and body == want, (head, n, len(body), len(want))
PY

printf 'put\nsystem\npower\nhuge\n0\nraw\n16385\n' | helper >"$T/out" 2>"$T/h.err" || true
printf 'error\ntoo large\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" || bad "oversize: $(od -An -tx1 "$T/out")"

printf 'list\nsystem\npower\n' | helper >"$T/out" 2>"$T/h.err" || bad "list"
printf 'names\n2\nprofile\nwide\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" || bad "list: $(od -An -tx1 "$T/out")"

printf 'del\nsystem\npower\nwide\n' | helper >"$T/out" || bad "del"
printf 'ok\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" || bad "del: $(od -An -tx1 "$T/out")"
printf 'del\nsystem\npower\nwide\n' | helper >"$T/out" || bad "del missing"
printf 'none\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" || bad "del missing: $(od -An -tx1 "$T/out")"

# Stopped database is an error, not a missing row.
KANSO_PG_PORT=1 run_root "$T/kanso-settings" >"$T/out" 2>"$T/h.err" <<'EOF' || true
get
system
power
profile
EOF
printf 'error\ndatabase error\n' >"$T/expect"
cmp -s "$T/out" "$T/expect" \
	|| bad "dead database: $(od -An -tx1 "$T/out")"

# Ordinary accounts. ada may read a system node that is not secret, may
# write her own, and may not see a secret or another account's node.
$PSQL -d kanso -U ada_user -v ON_ERROR_STOP=1 <<'SQL' >"$T/rls.out" 2>"$T/rls.err" || true
SELECT encode(f.value, 'escape') FROM settings_nodes n
  JOIN settings_fields f ON f.node_id = n.id
  WHERE n.owner_role = 'system' AND n.app = 'power' AND n.name = 'profile';
INSERT INTO settings_nodes (owner_role, app, name, kind, secret)
  VALUES ('ada', 'power', 'own', 'raw', false);
INSERT INTO settings_fields (node_id, field, idx, type, value)
  SELECT id, '', 0, 0, convert_to('ada', 'UTF8') FROM settings_nodes
  WHERE owner_role = 'ada' AND app = 'power' AND name = 'own';
SQL
grep -q hello "$T/rls.out" || bad "ada could not read the system power node"
grep -q INSERT "$T/rls.out" || bad "ada could not write her own node: $(cat "$T/rls.err")"

# Secret node, written by the helper, hidden from ada.
sec=$(python3 - <<'PY'
print("put\nsystem\nbluetooth\n00:11:22:AA:BB:CC\n1\nraw\n5\nsecret")
PY
)
printf '%s' "$sec" | helper >/dev/null
$PSQL -d kanso -U ada_user -tA -c "SELECT count(*) FROM settings_nodes WHERE app = 'bluetooth'" \
	>"$T/secret.count" || bad "ada secret query failed"
[ "$(cat "$T/secret.count")" = 0 ] || bad "ada can see a secret node"

$PSQL -d kanso -U bea_user -tA -c "SELECT count(*) FROM settings_nodes WHERE owner_role = 'ada'" \
	>"$T/other.count" || bad "bea query failed"
[ "$(cat "$T/other.count")" = 0 ] || bad "bea can see ada's node"

if $PSQL -d kanso -U ada_user -c "INSERT INTO settings_nodes (owner_role, app, name, kind, secret) VALUES ('system', 'power', 'nope', 'raw', false)" \
		>"$T/sysins.out" 2>"$T/sysins.err"; then
	bad "ada wrote a system node"
fi
grep -qi 'row-level security\|permission denied\|new row violates' "$T/sysins.err" \
	|| bad "system insert failed for the wrong reason: $(cat "$T/sysins.err")"

# --- power file tests, then a node ----------------------------------------
g++ -std=c++17 -Wall -Wextra -Werror \
	-I "$ROOT/src/kanso/libs/include" \
	"$ROOT/src/kanso/tools/kanso-power.cpp" \
	"$ROOT/src/kanso/tools/SystemSettings.cpp" \
	-o "$T/kanso-power"
"$ROOT/src/kanso/tools/power_test.sh" "$T/kanso-power"

# The node test must not use the file-mode service. KANSO_POWER_NODES=1
# keeps sysfs under --root and the profile in the database.
PN=$T/pnode
mkdir -p "$PN"
export KANSO_POWER_NODES=1
printf 'profile=low\nidle=shallow\n' >"$T/old-power"
# Place the old file where the service imports it.
mkdir -p "$PN/data/kanso"
cp "$T/old-power" "$PN/data/kanso/power"
# A tiny sysfs so the service will answer.
C=$PN/sys/devices/system/cpu/cpufreq/policy0
mkdir -p "$C" "$PN/sys/devices/system/cpu/cpu0/cpuidle/state0"
ln -s /proc "$PN/proc"
printf acpi-cpufreq >"$C/scaling_driver"
printf 'ondemand performance schedutil' >"$C/scaling_available_governors"
printf ondemand >"$C/scaling_governor"
printf '800000 2800000' >"$C/scaling_available_frequencies"
printf 800000 >"$C/cpuinfo_min_freq"
printf 2800000 >"$C/cpuinfo_max_freq"
printf 2800000 >"$C/scaling_max_freq"
printf 1 >"$PN/sys/devices/system/cpu/cpufreq/boost"
printf POLL >"$PN/sys/devices/system/cpu/cpu0/cpuidle/state0/name"
printf 0 >"$PN/sys/devices/system/cpu/cpu0/cpuidle/state0/latency"
printf 0 >"$PN/sys/devices/system/cpu/cpu0/cpuidle/state0/disable"
# The helper answers only uid 0. The power service is root in production;
# the user namespace is how this test gets there.
unshare --user --map-root-user --kill-child "$T/kanso-power" \
	--serve --root "$PN" --socket "kanso-power-node-$$" \
	>"$T/power.log" 2>&1 &
ppid=$!
ok=0
for _ in 1 2 3 4 5 6 7 8 9 10; do
	if "$T/kanso-power" --socket "kanso-power-node-$$" get 2>/dev/null | grep -qx 'profile=low'; then
		ok=1
		break
	fi
	sleep 0.1
done
[ "$ok" = 1 ] || bad "power node did not come up as low"
[ ! -f "$PN/data/kanso/power" ] || { cat "$T/power.log" >&2; bad "power file was not deleted after import"; }
"$T/kanso-power" --socket "kanso-power-node-$$" profile performance >/dev/null \
	|| bad "power profile was not saved"
stop_serve
unshare --user --map-root-user --kill-child "$T/kanso-power" \
	--serve --root "$PN" --socket "kanso-power-node-$$" \
	>"$T/power2.log" 2>&1 &
ppid=$!
ok=0
for _ in 1 2 3 4 5 6 7 8 9 10; do
	if "$T/kanso-power" --socket "kanso-power-node-$$" get 2>/dev/null | grep -qx 'profile=performance'; then
		ok=1
		break
	fi
	sleep 0.1
done
[ "$ok" = 1 ] || bad "power node did not survive a restart"
stop_serve
unset KANSO_POWER_NODES

# --- bluetooth bonds --------------------------------------------------------
g++ -std=c++17 -Wall -Wextra -Werror \
	-I "$ROOT/src/kanso/servers/bluetooth" \
	-I "$ROOT/src/kanso/libs/include/flat" \
	-I "$ROOT/src/kanso/libs/include" \
	"$ROOT/src/kanso/servers/bluetooth/tests/bond_node_drive.cpp" \
	"$ROOT/src/kanso/servers/bluetooth/BondStore.cpp" \
	"$ROOT/src/kanso/tools/SystemSettings.cpp" \
	-pthread \
	-o "$T/bond_node_drive"
KANSO_BOND_NODES=1 run_root "$T/bond_node_drive" "$T/bonds"
count=$($PSQL -d kanso -U ada_user -tA -c "SELECT count(*) FROM settings_nodes WHERE app = 'bluetooth' AND name = '00:11:22:AA:BB:CC'")
[ "$count" = 0 ] || bad "ada can see the imported bond"
count=$($PSQL -d kanso -U ada_user -tA -c "SELECT count(*) FROM settings_nodes WHERE app = 'bluetooth' AND name = 'settings'")
[ "$count" = 1 ] || bad "ada cannot see the non-secret adapter settings ($count)"

if [ "$fail" -ne 0 ]; then
	say "lane26_test: failed"
	exit 1
fi
say "lane26_test: ok"
