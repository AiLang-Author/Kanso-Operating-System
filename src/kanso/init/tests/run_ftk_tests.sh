#!/bin/bash
# FileTree's kernel view, K1 (docs/plan/FILETREE_KERNEL_VIEW.md): the
# server answers /dev/fuse for a private FileTree, and ordinary Linux tools
# read it: ls, cat, cmp, grep -r, stat. Every change answers EROFS.
#
# On the host fusermount3 mounts (Init mounts as root on Kanso) and hands
# the /dev/fuse fd back over _FUSE_COMMFD; the server gets it in
# KANSO_FTK_FD. PostgreSQL is a private instance; the host cluster on 5432
# is not used.
set -u
SERVER=${1:?ftk_serve binary}
PGDIR=""
WORKDIR=""
MNT=""
SRVPID=""

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "PASS: $*"; }

cleanup() {
    if [ -n "$MNT" ] && mountpoint -q "$MNT" 2>/dev/null; then
        fusermount3 -u -z "$MNT" 2>/dev/null || true
    fi
    if [ -n "$SRVPID" ]; then
        kill "$SRVPID" 2>/dev/null || true
        sleep 0.2
        kill -9 "$SRVPID" 2>/dev/null || true
    fi
    if [ -n "$PGDIR" ] && [ -d "$PGDIR" ]; then
        "$PGCTL" -D "$PGDIR" -m immediate stop >/dev/null 2>&1 || true
        rm -rf "$PGDIR"
    fi
    if [ -n "$WORKDIR" ] && [ -z "${FTK_KEEP:-}" ]; then rm -rf "$WORKDIR"; fi
}
trap cleanup EXIT

[ -x "$SERVER" ] || fail "missing $SERVER"
command -v fusermount3 >/dev/null || { echo "SKIP: no fusermount3"; exit 0; }
[ -c /dev/fuse ] || { echo "SKIP: no /dev/fuse"; exit 0; }

PGBASE=/usr/lib/postgresql/16/bin
[ -x "$PGBASE/initdb" ] || fail "missing $PGBASE/initdb"
PGCTL=$PGBASE/pg_ctl

port_busy() {
    python3 -c 'import socket,sys
s=socket.socket(); s.settimeout(0.2)
sys.exit(0 if s.connect_ex(("127.0.0.1", int(sys.argv[1])))==0 else 1)' "$1"
}

PORT=""
for p in $(seq 54329 54339); do
    if ! port_busy "$p"; then PORT=$p; break; fi
done
[ -n "$PORT" ] || fail "no free postgres port in 54329-54339"

PGDIR=$(mktemp -d /tmp/kanso-ftk-pg.XXXXXX)
WORKDIR=$(mktemp -d /tmp/kanso-ftk-test.XXXXXX)
MNT=$WORKDIR/users
mkdir -p "$MNT" "$WORKDIR/blobs"
USER_NAME=$(id -un)

"$PGBASE/initdb" -D "$PGDIR" -A trust -U "$USER_NAME" --no-instructions >"$WORKDIR/initdb.log" 2>&1 \
    || { cat "$WORKDIR/initdb.log" >&2; fail "initdb"; }
"$PGCTL" -D "$PGDIR" -l "$WORKDIR/pg.log" -w -o "-c listen_addresses=127.0.0.1 -c port=$PORT -c unix_socket_directories=$PGDIR" start \
    >/dev/null || { cat "$WORKDIR/pg.log" >&2; fail "pg_ctl start"; }
"$PGBASE/createdb" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" kanso || fail "createdb kanso"

export KANSO_PG_HOST=127.0.0.1
export KANSO_PG_PORT=$PORT
export KANSO_PG_DB=kanso
export KANSO_PG_USER=$USER_NAME
export KANSO_FTK_BLOBS=$WORKDIR/blobs/

# Mount with fusermount3, take the fd it sends back, and start the server
# holding it. Prints the server's pid.
python3 -I - "$MNT" "$SERVER" "$WORKDIR/server.log" <<'PY' >"$WORKDIR/pid" || fail "mount"
import array, os, socket, subprocess, sys
mnt, server, log = sys.argv[1:4]
ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
env = dict(os.environ, _FUSE_COMMFD=str(theirs.fileno()))
subprocess.run(["fusermount3", "-o", "nosuid,nodev,noexec,fsname=kanso-files,subtype=kanso", "--", mnt],
               env=env, pass_fds=[theirs.fileno()], check=True)
theirs.close()
fds = array.array("i")
msg, anc, _, _ = ours.recvmsg(1, socket.CMSG_LEN(fds.itemsize))
for level, kind, data in anc:
    if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
        fds.frombytes(data[:fds.itemsize])
if not fds:
    sys.exit("fusermount3 sent no fd")
fd = fds[0]
env = dict(os.environ, KANSO_FTK_FD=str(fd))
out = open(log, "w")
p = subprocess.Popen([server], env=env, pass_fds=[fd], stdout=out, stderr=subprocess.STDOUT)
os.close(fd)
print(p.pid)
PY
SRVPID=$(cat "$WORKDIR/pid")

for _ in $(seq 1 100); do
    grep -q "ftk: ready" "$WORKDIR/server.log" 2>/dev/null && break
    kill -0 "$SRVPID" 2>/dev/null || { cat "$WORKDIR/server.log" >&2; echo "log: $WORKDIR" >&2; fail "server exited"; }
    sleep 0.1
done
grep -q "ftk: ready" "$WORKDIR/server.log" || { cat "$WORKDIR/server.log" >&2; fail "server not ready"; }

# Each check runs under timeout: a server that stops answering hangs the
# caller in the kernel, and the lazy unmount in cleanup releases it.
T="timeout 10"

out=$($T ls "$MNT/tester") || fail "ls tester"
[ "$out" = "$(printf 'Desktop\nDocuments')" ] || fail "ls tester: $out"
pass "ls lists a folder"

out=$($T ls -la "$MNT/tester/Desktop") || fail "ls -la"
echo "$out" | grep -q "hello.txt" || fail "ls -la: $out"
echo "$out" | grep -q "big.bin" || fail "ls -la: $out"
pass "ls -la lists names and attributes"

out=$($T cat "$MNT/tester/Desktop/hello.txt") || fail "cat"
[ "$out" = "hello kanso" ] || fail "cat: $out"
pass "cat reads a small file"

python3 -I -c 'import sys
sys.stdout.buffer.write(bytes(i % 251 for i in range(300000)))' >"$WORKDIR/big.ref"
$T cmp "$WORKDIR/big.ref" "$MNT/tester/Desktop/big.bin" || fail "cmp big.bin"
pass "cmp: a 300000-byte file reads back byte for byte"

out=$($T dd if="$MNT/tester/Desktop/big.bin" bs=1 skip=250000 count=4 status=none | od -An -tu1 | tr -s ' ')
[ "$out" = " $((250000 % 251)) $((250001 % 251)) $((250002 % 251)) $((250003 % 251))" ] || fail "read at offset: $out"
pass "a read at an offset returns those bytes"

out=$($T grep -r "kanso" "$MNT/tester") || fail "grep -r"
echo "$out" | grep -q "Desktop/hello.txt:hello kanso" || fail "grep -r: $out"
pass "grep -r walks the tree"

out=$($T stat -c '%s %F %u' "$MNT/tester/Desktop/hello.txt") || fail "stat"
[ "$out" = "12 regular file $(id -u)" ] || fail "stat: $out"
out=$($T stat -c '%F' "$MNT/tester/Documents") || fail "stat dir"
[ "$out" = "directory" ] || fail "stat dir: $out"
t=$($T stat -c '%Y' "$MNT/tester/Documents") || fail "stat time"
[ "$t" -gt 1600000000 ] || fail "folder time is not wall time: $t"
pass "stat reports size, type, owner and a wall-clock time"

$T test -e "$MNT/tester/missing" && fail "missing file exists"
pass "a missing name is ENOENT"

err=$($T touch "$MNT/tester/Desktop/new.txt" 2>&1) && fail "touch succeeded"
echo "$err" | grep -q "Read-only file system" || fail "touch: $err"
err=$($T sh -c "echo x >> '$MNT/tester/Desktop/hello.txt'" 2>&1) && fail "append succeeded"
echo "$err" | grep -q "Read-only file system" || fail "append: $err"
err=$($T mkdir "$MNT/tester/new" 2>&1) && fail "mkdir succeeded"
echo "$err" | grep -q "Read-only file system" || fail "mkdir: $err"
err=$($T rm "$MNT/tester/Desktop/hello.txt" 2>&1) && fail "rm succeeded"
echo "$err" | grep -q "Read-only file system" || fail "rm: $err"
pass "creating, appending, mkdir and rm answer EROFS"

if unshare -rm true 2>/dev/null; then
    err=$($T unshare -rm cat "$MNT/tester/Desktop/hello.txt" 2>&1) && fail "another mount namespace read: $err"
    echo "$err" | grep -q "Permission denied" || fail "another mount namespace: $err"
    pass "a caller in another mount namespace is refused"
else
    echo "SKIP: unshare -rm not allowed here"
fi

df_out=$($T df "$MNT") || fail "df"
pass "statfs answers"

fusermount3 -u "$MNT" || fail "unmount"
for _ in $(seq 1 50); do
    kill -0 "$SRVPID" 2>/dev/null || break
    sleep 0.1
done
kill -0 "$SRVPID" 2>/dev/null && fail "server still running after unmount"
SRVPID=""
pass "the server exits when its mount goes away"

echo "ALL FTK TESTS PASSED"
