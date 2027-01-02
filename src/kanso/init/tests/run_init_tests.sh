#!/bin/bash
# INIT lane acceptance: dependency order, run_as, env_vars, reverse stop,
# and the control-socket permission check.
# Never calls reboot(2). KANSO_INIT_TEST is set for every init process.
# PostgreSQL is a private instance; the host cluster on 5432 is not used.
set -u
INITBIN=${1:?init binary}
SVCBIN=${2:?service daemon}
STUB=${3:?stub service}
PGDIR=""
PIDS=()

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "PASS: $*"; }

cleanup() {
    local p
    for p in "${PIDS[@]:-}"; do
        [ -n "$p" ] || continue
        [ "$p" = 1 ] && continue
        kill "$p" 2>/dev/null || true
    done
    sleep 0.2
    for p in "${PIDS[@]:-}"; do
        [ -n "$p" ] || continue
        [ "$p" = 1 ] && continue
        kill -9 "$p" 2>/dev/null || true
    done
    if [ -n "$PGDIR" ] && [ -d "$PGDIR" ]; then
        if [ -n "${PGCTL:-}" ]; then
            "$PGCTL" -D "$PGDIR" -m immediate stop >/dev/null 2>&1 || true
        fi
        rm -rf "$PGDIR"
    fi
}
trap cleanup EXIT

[ -x "$INITBIN" ] || fail "missing $INITBIN"
[ -x "$SVCBIN" ] || fail "missing $SVCBIN"
[ -x "$STUB" ] || fail "missing $STUB"
case "$STUB" in
    *\'*) fail "stub path contains a quote" ;;
esac

# The tests send STOP, REBOOT and POWEROFF to these names. On a running
# Kanso they are the machine's own, so the tests do not start there.
python3 - <<'PY' || fail "this is a running Kanso: run these tests on another machine or in a VM"
import socket, sys
for name in ("kanso/init/control", "kanso/init/svcctl"):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(2)
    try:
        s.connect("\0" + name)
    except ConnectionRefusedError:
        continue
    except OSError:
        pass
    sys.exit(1)
PY

PGBASE=/usr/lib/postgresql/16/bin
[ -x "$PGBASE/initdb" ] || fail "missing $PGBASE/initdb"
INITDB=$PGBASE/initdb
PGCTL=$PGBASE/pg_ctl
CREATEDB=$PGBASE/createdb
PSQL=$PGBASE/psql

port_busy() {
    python3 -c 'import socket,sys
s=socket.socket(); s.settimeout(0.2)
r=s.connect_ex(("127.0.0.1", int(sys.argv[1])))
sys.exit(0 if r==0 else 1)' "$1"
}

PORT=""
p=54329
while [ "$p" -le 54339 ]; do
    if ! port_busy "$p"; then
        PORT=$p
        break
    fi
    p=$((p + 1))
done
[ -n "$PORT" ] || fail "no free postgres port in 54329-54339"
[ "$PORT" != 5432 ]

PGDIR=$(mktemp -d /tmp/kanso-init-pg.XXXXXX)
WORKDIR=$(mktemp -d /tmp/kanso-init-test.XXXXXX)
USER_NAME=$(id -un)
USER_UID=$(id -u)
case "$USER_NAME" in
    *\'*) fail "user name contains a quote" ;;
esac

"$INITDB" -D "$PGDIR" -A trust -U "$USER_NAME" --no-instructions >"$WORKDIR/initdb.log" 2>&1 \
    || { cat "$WORKDIR/initdb.log" >&2; fail "initdb"; }
# Tests run in parallel and may pick the same free port: a start that
# loses the race moves on to the next port.
started=""
while [ "$PORT" -le 54339 ]; do
    if ! port_busy "$PORT" && "$PGCTL" -D "$PGDIR" -l "$WORKDIR/pg.log" -w \
        -o "-c listen_addresses=127.0.0.1 -c port=$PORT -c unix_socket_directories=$PGDIR" \
        start >/dev/null 2>&1; then
        started=1
        break
    fi
    PORT=$((PORT + 1))
done
[ -n "$started" ] || { cat "$WORKDIR/pg.log" >&2; fail "pg_ctl start"; }
echo "postgres on 127.0.0.1:$PORT as $USER_NAME"
"$CREATEDB" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" kanso \
    || fail "createdb kanso"

export KANSO_PG_HOST=127.0.0.1
export KANSO_PG_PORT=$PORT
export KANSO_PG_DB=kanso
export KANSO_PG_USER=$USER_NAME
export KANSO_PG_PASS=
export KANSO_PG_EXTERNAL=1
export KANSO_INIT_TEST=1
export KANSO_READY_SECS=3
export KANSO_SVC_BIN=$SVCBIN

sock_cmd() {
    # Permission is checked before the line is read, so a denied peer is
    # closed as soon as it connects. sendall then raises EPIPE even though
    # the reply is already in the socket buffer. Keep that reply.
    python3 - "$1" "$2" <<'PY'
import socket, sys
path, cmd = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3)
s.connect("\0" + path)
try:
    s.sendall((cmd + "\n").encode())
except OSError:
    pass
data = b""
try:
    while len(data) < 128:
        chunk = s.recv(128)
        if not chunk:
            break
        data += chunk
        if b"\n" in data:
            break
except OSError:
    pass
sys.stdout.write(data.decode("utf-8", "replace"))
PY
}

wait_sock() {
    local path=$1 i out
    for i in $(seq 1 50); do
        out=$(sock_cmd "$path" "PING" 2>/dev/null || true)
        if echo "$out" | grep -q "ERR"; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

wait_log() {
    local file=$1 i
    for i in $(seq 1 80); do
        if grep -q "start alpha" "$file" && grep -q "start beta" "$file" && grep -q "start gamma" "$file"; then
            return 0
        fi
        sleep 0.2
    done
    return 1
}

check_order() {
    python3 - "$1" <<'PY'
import sys
text = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def pos(s):
    for i, line in enumerate(text):
        if s in line:
            return i
    return -1
a, b, g = pos("start alpha"), pos("start beta"), pos("start gamma")
sg, sb, sa = pos("stop gamma"), pos("stop beta"), pos("stop alpha")
err = 0
def need(cond, msg):
    global err
    if not cond:
        print("FAIL", msg)
        err = 1
need(0 <= a < b < g, "start order %s %s %s" % (a, b, g))
need(0 <= sg < sb < sa, "stop order %s %s %s" % (sg, sb, sa))
need(pos("start baduser") < 0, "baduser was started")
need(pos("run_as failed baduser") >= 0, "missing run_as failed baduser")
sys.exit(err)
PY
}

check_stub() {
    python3 - "$1" "$2" <<'PY'
import sys
text = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
uid = sys.argv[2]
want = [
    "start alpha uid=%s marker=" % uid,
    "start beta uid=%s marker=beta-ok" % uid,
    "start gamma uid=%s marker=" % uid,
]
err = 0
for w in want:
    if w not in text:
        print("FAIL stub missing", w)
        err = 1
for line in text:
    if "baduser" in line:
        print("FAIL stub started baduser", line)
        err = 1
sys.exit(err)
PY
}

echo "bootstrap"
KANSO_BOOTSTRAP_ONLY=1 timeout 60 "$INITBIN" >"$WORKDIR/boot.log" 2>&1 || { cat "$WORKDIR/boot.log" >&2; fail "bootstrap"; }
grep -q "bootstrap only" "$WORKDIR/boot.log" || { cat "$WORKDIR/boot.log" >&2; fail "bootstrap did not finish"; }

"$PSQL" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -v ON_ERROR_STOP=1 \
    >"$WORKDIR/sql.log" 2>&1 <<SQL || { cat "$WORKDIR/sql.log" >&2; fail "seed sql"; }
DELETE FROM services;
INSERT INTO services (name, display_name, binary_path, autostart, restart_policy, depends_on, run_as, priority, enabled, env_vars)
VALUES
('gamma', 'gamma', '$STUB', true, 'never', 'beta', '$USER_NAME', 5, true, ''),
('alpha', 'alpha', '$STUB', true, 'never', '', '$USER_NAME', 10, true, ''),
('beta', 'beta', '$STUB', true, 'never', 'alpha', '$USER_NAME', 20, true, 'KANSO_MARKER=beta-ok'),
('baduser', 'baduser', '$STUB', true, 'never', '', 'root', 50, true, '');
SQL

DLOG=$WORKDIR/daemon-a.log
SLOG=$WORKDIR/stub-a.log
: >"$DLOG"
: >"$SLOG"
export KANSO_SVC_LOG=$DLOG
export KANSO_STUB_LOG=$SLOG
echo "phase A daemon (uid $USER_UID)"
"$SVCBIN" >"$WORKDIR/svc-a.out" 2>&1 &
DPID=$!
PIDS+=("$DPID")
wait_log "$DLOG" || { echo "--- daemon log ---"; cat "$DLOG" >&2; echo "--- stub ---"; cat "$SLOG" >&2; echo "--- out ---"; cat "$WORKDIR/svc-a.out" >&2; fail "phase A services did not start"; }
STOP_OUT=$(sock_cmd "kanso/init/svcctl" "STOP" || true)
echo "$STOP_OUT" | grep -q "OK" || { echo "$STOP_OUT" >&2; fail "phase A STOP reply"; }
for _i in $(seq 1 50); do
    kill -0 "$DPID" 2>/dev/null || break
    sleep 0.1
done
kill -0 "$DPID" 2>/dev/null && fail "phase A daemon still running"
wait "$DPID" || true
check_order "$DLOG" || { cat "$DLOG" >&2; fail "phase A order"; }
check_stub "$SLOG" "$USER_UID" || { cat "$SLOG" >&2; fail "phase A stub"; }
pass "phase A order, env, run_as, reverse stop"

echo "permission deny (registrar uid 0, peer $USER_UID)"
# The signed-in account may also use the control socket (Ctrl_Allowed:
# Deskbar's Shutdown runs as it). The seeded admin's unix_uid can equal
# this runner's uid, which would make the runner that account: no
# account holds the runner's uid in this phase.
"$PSQL" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -v ON_ERROR_STOP=1 -qc \
    "UPDATE users SET unix_uid = NULL WHERE unix_uid = $USER_UID" \
    >"$WORKDIR/deny-sql.log" 2>&1 || { cat "$WORKDIR/deny-sql.log" >&2; fail "deny phase account uid"; }
DENY_ACTION=$WORKDIR/deny.action
rm -f "$DENY_ACTION"
export KANSO_INIT_ACTION=$DENY_ACTION
export KANSO_SKIP_DAEMON=1
export KANSO_REGISTRAR_UID=0
timeout 25 "$INITBIN" >"$WORKDIR/deny.out" 2>&1 &
IPID=$!
PIDS+=("$IPID")
wait_sock "kanso/init/control" || { cat "$WORKDIR/deny.out" >&2; fail "control socket did not appear"; }
DENY1=$(sock_cmd "kanso/init/control" "POWEROFF" || true)
echo "$DENY1" | grep -q "ERR permission" || { echo "reply [$DENY1]" >&2; fail "POWEROFF was not denied"; }
DENY2=$(sock_cmd "kanso/init/control" "REBOOT" || true)
echo "$DENY2" | grep -q "ERR permission" || { echo "reply [$DENY2]" >&2; fail "REBOOT was not denied"; }
kill -0 "$IPID" 2>/dev/null || fail "init exited after a denied command"
[ ! -f "$DENY_ACTION" ] || fail "action file written on a denied command"
kill "$IPID" 2>/dev/null || true
wait "$IPID" 2>/dev/null || true
pass "control socket denies a peer that is not root, the registrar or the signed-in account"

echo "allowed registrar uid $USER_UID"
ALLOW_ACTION=$WORKDIR/allow.action
rm -f "$ALLOW_ACTION"
export KANSO_INIT_ACTION=$ALLOW_ACTION
export KANSO_REGISTRAR_UID=$USER_UID
timeout 20 "$INITBIN" >"$WORKDIR/allow.out" 2>&1 &
APID=$!
PIDS+=("$APID")
wait_sock "kanso/init/control" || { cat "$WORKDIR/allow.out" >&2; fail "allow socket"; }
UNK=$(sock_cmd "kanso/init/control" "NOPE" || true)
echo "$UNK" | grep -q "ERR unknown command" || { echo "reply [$UNK]" >&2; fail "unknown command"; }
kill -0 "$APID" 2>/dev/null || fail "init died on unknown command"
RE=$(sock_cmd "kanso/init/control" "REBOOT" || true)
echo "$RE" | grep -q "OK" || { echo "reply [$RE]" >&2; cat "$WORKDIR/allow.out" >&2; fail "REBOOT reply"; }
for _i in $(seq 1 50); do
    kill -0 "$APID" 2>/dev/null || break
    sleep 0.1
done
kill -0 "$APID" 2>/dev/null && fail "init still alive after REBOOT"
wait "$APID" 2>/dev/null || true
grep -q "REBOOT" "$ALLOW_ACTION" || { cat "$ALLOW_ACTION" 2>/dev/null >&2; fail "action file is not REBOOT"; }
pass "unknown command and test-mode REBOOT"

echo "phase B inside user+pid namespace"
"$PSQL" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -v ON_ERROR_STOP=1 <<SQL \
    || fail "phase B sql"
UPDATE services SET run_as = 'root' WHERE name IN ('alpha', 'beta', 'gamma');
UPDATE services SET run_as = 'nobody' WHERE name = 'baduser';
SQL
DLOGB=$WORKDIR/daemon-b.log
SLOGB=$WORKDIR/stub-b.log
: >"$DLOGB"
: >"$SLOGB"
export KANSO_SVC_LOG=$DLOGB
export KANSO_STUB_LOG=$SLOGB
unset KANSO_SKIP_DAEMON || true
unset KANSO_REGISTRAR_UID || true
timeout 40 unshare --user --map-root-user --pid --fork --kill-child=SIGKILL --mount-proc \
    "$SVCBIN" >"$WORKDIR/svc-b.out" 2>&1 &
BPID=$!
PIDS+=("$BPID")
wait_log "$DLOGB" || { echo "--- daemon ---"; cat "$DLOGB" >&2; echo "--- stub ---"; cat "$SLOGB" >&2; echo "--- out ---"; cat "$WORKDIR/svc-b.out" >&2; fail "phase B services did not start"; }
STOPB=$(sock_cmd "kanso/init/svcctl" "STOP" || true)
echo "$STOPB" | grep -q "OK" || { echo "$STOPB" >&2; fail "phase B STOP reply"; }
for _i in $(seq 1 50); do
    kill -0 "$BPID" 2>/dev/null || break
    sleep 0.1
done
kill -0 "$BPID" 2>/dev/null && fail "phase B daemon still running"
wait "$BPID" 2>/dev/null || true
check_order "$DLOGB" || { cat "$DLOGB" >&2; fail "phase B order"; }
check_stub "$SLOGB" "0" || { cat "$SLOGB" >&2; fail "phase B stub uid"; }
pass "phase B root run_as and nobody fail-closed"

echo "root peer allowed when registrar uid is not 0"
ROOT_ACTION=$WORKDIR/root.action
rm -f "$ROOT_ACTION"
export KANSO_INIT_ACTION=$ROOT_ACTION
export KANSO_SKIP_DAEMON=1
export KANSO_REGISTRAR_UID=1
export KANSO_INIT_TEST=1
timeout 25 unshare --user --map-root-user --pid --fork --kill-child=SIGKILL --mount-proc \
    "$INITBIN" >"$WORKDIR/root.out" 2>&1 &
RPID=$!
PIDS+=("$RPID")
wait_sock "kanso/init/control" || { cat "$WORKDIR/root.out" >&2; fail "root control socket"; }
ROOT_OUT=$(sock_cmd "kanso/init/control" "POWEROFF" || true)
echo "$ROOT_OUT" | grep -q "OK" || { echo "reply [$ROOT_OUT]" >&2; cat "$WORKDIR/root.out" >&2; fail "root POWEROFF"; }
for _i in $(seq 1 50); do
    kill -0 "$RPID" 2>/dev/null || break
    sleep 0.1
done
kill -0 "$RPID" 2>/dev/null && fail "namespace init still alive after POWEROFF"
wait "$RPID" 2>/dev/null || true
grep -q "POWEROFF" "$ROOT_ACTION" || { cat "$ROOT_ACTION" 2>/dev/null >&2; cat "$WORKDIR/root.out" >&2; fail "action file is not POWEROFF"; }
pass "uid 0 may POWEROFF when it is not the registrar uid"

echo "phase C restart backoff and dependencies"
"$PSQL" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -v ON_ERROR_STOP=1 \
    >"$WORKDIR/sqlc.log" 2>&1 <<SQL || { cat "$WORKDIR/sqlc.log" >&2; fail "phase C sql"; }
DELETE FROM services;
INSERT INTO services (name, display_name, binary_path, autostart, restart_policy, depends_on, run_as, priority, enabled, env_vars)
VALUES
('base', 'base', '$STUB', true, 'always', '', '$USER_NAME', 10, true, ''),
('needy', 'needy', '$STUB', true, 'always', 'base', '$USER_NAME', 20, true, ''),
('crashy', 'crashy', '$STUB', true, 'always', '', '$USER_NAME', 30, true, 'KANSO_STUB_EXIT_MS=800');
SQL
DLOGC=$WORKDIR/daemon-c.log
: >"$DLOGC"
export KANSO_SVC_LOG=$DLOGC
export KANSO_STUB_LOG=$WORKDIR/stub-c.log
unset KANSO_SKIP_DAEMON KANSO_REGISTRAR_UID KANSO_INIT_TEST || true
"$SVCBIN" >"$WORKDIR/svc-c.out" 2>&1 &
CPID=$!
PIDS+=("$CPID")
for _i in $(seq 1 80); do
    grep -q "start needy" "$DLOGC" && grep -q "start crashy" "$DLOGC" && break
    sleep 0.2
done
grep -q "start needy" "$DLOGC" || { cat "$DLOGC" >&2; fail "phase C services did not start"; }
svc_pid() {  # the stub whose KANSO_SERVICE_NAME is $1
    local p
    for p in $(pgrep -P "$CPID"); do
        tr '\0' '\n' <"/proc/$p/environ" 2>/dev/null | grep -qx "KANSO_SERVICE_NAME=$1" && { echo "$p"; return 0; }
    done
    return 1
}
# Kill a service and the one that depends on it together, as app_server
# and input_server were. needy must come back, after base is up again.
BASE=$(svc_pid base) || fail "no base pid"
NEEDY=$(svc_pid needy) || fail "no needy pid"
kill "$BASE" "$NEEDY"
sleep 6
STOPC=$(sock_cmd "kanso/init/svcctl" "STOP" || true)
echo "$STOPC" | grep -q "OK" || { echo "$STOPC" >&2; fail "phase C STOP reply"; }
for _i in $(seq 1 50); do
    kill -0 "$CPID" 2>/dev/null || break
    sleep 0.1
done
wait "$CPID" 2>/dev/null || true
python3 - "$DLOGC" <<'PY' || { cat "$DLOGC" >&2; fail "phase C"; }
import sys
lines = [l.strip() for l in open(sys.argv[1])]
def idx(text, nth=1):
    hits = [i for i, l in enumerate(lines) if l == text]
    return hits[nth - 1] if len(hits) >= nth else None
err = 0
crashy = sum(1 for l in lines if l == "start crashy")
if not 2 <= crashy <= 4:
    print("FAIL crashy started %d times in ~6 s; backoff should allow 2-4" % crashy); err = 1
for want in ("restart crashy in 500 ms", "restart crashy in 1000 ms"):
    if want not in lines:
        print("FAIL missing", want); err = 1
b2, n2 = idx("start base", 2), idx("start needy", 2)
if b2 is None:
    print("FAIL base was not restarted"); err = 1
if n2 is None:
    print("FAIL needy was not restarted (the input_server bug)"); err = 1
if b2 is not None and n2 is not None and n2 < b2:
    print("FAIL needy restarted before base was back"); err = 1
if any(l.startswith("giving up") for l in lines):
    print("FAIL gave up within 6 s"); err = 1
sys.exit(err)
PY
pass "phase C backoff, restart after a dependency, no give-up"

echo "ALL INIT TESTS PASSED"
