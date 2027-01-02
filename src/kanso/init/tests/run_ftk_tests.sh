#!/bin/bash
# FileTree's kernel view, K1 and K2 (docs/plan/FILETREE_KERNEL_VIEW.md):
# the server answers /dev/fuse for a private FileTree, and ordinary Linux
# tools read and change it: ls, cat, cmp, grep -r, stat; create, append,
# truncate, chmod, touch, mv, rm, rmdir; save by rename keeping Kanso
# attributes; vim and git.
#
# On the host fusermount3 mounts (Init mounts as root on Kanso) and hands
# the /dev/fuse fd back over _FUSE_COMMFD; the server gets it in
# KANSO_FTK_FD. PostgreSQL is a private instance; the host cluster on 5432
# is not used.
set -u
SERVER=${1:?ftk_serve binary}
SOCKSERVER=${2:-}
SHARECHECK=${3:-}
ACCOUNTS=${4:-}
DEVCMD=${5:-}
TOOLSCMD=${6:-}
PGDIR=""
WORKDIR=""
MNT=""
SRVPID=""
SOCKPID=""

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "PASS: $*"; }

cleanup() {
    if [ -n "$MNT" ] && mountpoint -q "$MNT" 2>/dev/null; then
        fusermount3 -u -z "$MNT" 2>/dev/null || true
    fi
    if [ -n "$SOCKPID" ]; then kill -9 "$SOCKPID" 2>/dev/null || true; fi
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
"$PGBASE/createdb" -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" kanso || fail "createdb kanso"

export KANSO_PG_HOST=127.0.0.1
export KANSO_PG_PORT=$PORT
export KANSO_PG_DB=kanso
export KANSO_PG_USER=$USER_NAME
export PGCONNECT_TIMEOUT=5
export KANSO_FTK_BLOBS=$WORKDIR/blobs/
# K4: socket changes reach the mount as notices; a FIFO stands in for
# Init's pipe between the two test servers.
mkfifo "$WORKDIR/notice" || fail "mkfifo"
export KANSO_FTK_NOTICE=$WORKDIR/notice
export KANSO_FTGEN=$WORKDIR/filetree.gen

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
[ "$out" = "$(printf 'Desktop\nDocuments\nDownloads')" ] || fail "ls tester: $out"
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

# --- K2: writes ---------------------------------------------------------
W=$MNT/tester/work
$T mkdir "$W" || fail "mkdir"
[ -d "$W" ] || fail "mkdir: no folder"
pass "mkdir makes a folder"

$T sh -c "printf 'one\n' > '$W/a.txt'" || fail "create"
[ "$($T cat "$W/a.txt")" = "one" ] || fail "create: $($T cat "$W/a.txt")"
$T sh -c "printf 'two\n' >> '$W/a.txt'" || fail "append"
[ "$($T cat "$W/a.txt")" = "$(printf 'one\ntwo')" ] || fail "append: $($T cat "$W/a.txt")"
$T sh -c "printf 'ONE\n' > '$W/a.txt'" || fail "overwrite"
[ "$($T cat "$W/a.txt")" = "ONE" ] || fail "overwrite: $($T cat "$W/a.txt")"
pass "create, append and overwrite"

$T truncate -s 2 "$W/a.txt" || fail "truncate"
[ "$($T stat -c %s "$W/a.txt")" = 2 ] || fail "truncate size"
[ "$($T cat "$W/a.txt")" = "ON" ] || fail "truncate content"
pass "truncate cuts the file"

head -c 3000000 /dev/urandom > "$WORKDIR/rand.ref"
$T cp "$WORKDIR/rand.ref" "$W/rand.bin" || fail "cp 3 MB"
$T cmp "$WORKDIR/rand.ref" "$W/rand.bin" || fail "cmp 3 MB"
printf 'XYZ' | $T dd of="$W/rand.bin" bs=1 seek=1000000 conv=notrunc status=none || fail "dd notrunc"
printf 'XYZ' | dd of="$WORKDIR/rand.ref" bs=1 seek=1000000 conv=notrunc status=none
$T cmp "$WORKDIR/rand.ref" "$W/rand.bin" || fail "write in the middle"
[ "$($T stat -c %s "$W/rand.bin")" = 3000000 ] || fail "size after a middle write"
pass "a 3 MB copy and a write in the middle read back byte for byte"

$T chmod 600 "$W/a.txt" || fail "chmod"
[ "$($T stat -c %a "$W/a.txt")" = 600 ] || fail "chmod: $($T stat -c %a "$W/a.txt")"
$T touch -d "2021-02-03 04:05:06 UTC" "$W/a.txt" || fail "touch -d"
[ "$($T stat -c %Y "$W/a.txt")" = 1612325106 ] || fail "mtime: $($T stat -c %Y "$W/a.txt")"
pass "chmod and touch -d set mode and time"

$T mv "$W/a.txt" "$W/b.txt" || fail "rename"
[ ! -e "$W/a.txt" ] && [ "$($T cat "$W/b.txt")" = "ON" ] || fail "rename result"
$T mkdir "$W/sub" || fail "mkdir sub"
$T mv "$W/b.txt" "$W/sub/c.txt" || fail "move across folders"
[ "$($T cat "$W/sub/c.txt")" = "ON" ] || fail "moved content"
pass "rename and move across folders"

err=$($T rmdir "$W/sub" 2>&1) && fail "rmdir of a full folder succeeded"
echo "$err" | grep -q "Directory not empty" || fail "rmdir full: $err"
$T rm "$W/sub/c.txt" || fail "rm"
[ ! -e "$W/sub/c.txt" ] || fail "rm left the file"
$T rmdir "$W/sub" || fail "rmdir"
[ ! -e "$W/sub" ] || fail "rmdir left the folder"
pass "rm, and rmdir only of an empty folder"

err=$($T ln "$W/rand.bin" "$W/hard" 2>&1) && fail "hard link succeeded"
echo "$err" | grep -q "Operation not permitted" || fail "ln: $err"
err=$($T chown 4242 "$W/rand.bin" 2>&1) && fail "chown succeeded"
pass "hard links and chown to another uid are refused"

# Save by rename, as editors do: the document keeps its Kanso attribute.
H=$MNT/tester/Desktop/hello.txt
python3 -I - "$H" <<'PYEOF' || fail "save by rename"
import os, sys
path = sys.argv[1]
tmp = os.path.join(os.path.dirname(path), ".hello.txt.tmp")
with open(tmp, "w") as f:
    f.write("hello again\n")
    f.flush()
    os.fsync(f.fileno())
os.replace(tmp, path)
PYEOF
[ "$($T cat "$H")" = "hello again" ] || fail "save by rename content: $($T cat "$H")"
attr=$(psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -Atc \
    "SELECT convert_from(a.value, 'UTF8') FROM file_attributes a JOIN files f ON f.id = a.file_id WHERE f.name = 'hello.txt' AND a.name = 'META:note'")
[ "$attr" = "keep me" ] || fail "save by rename lost the attribute: '$attr'"
n=$(psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -Atc "SELECT count(*) FROM files WHERE name LIKE '%hello.txt%'")
[ "$n" = 1 ] || fail "save by rename left $n rows"
pass "save by rename replaces the file and keeps its Kanso attributes"

# vim saves (swap file, write, rename or rewrite), as a person would.
if command -v vim >/dev/null; then
    $T sh -c "printf 'line one\n' > '$W/v.txt'"
    HOME=$WORKDIR $T vim -u NONE -i NONE -n -es -c 'normal Goline two' -c 'wq' "$W/v.txt" </dev/null || fail "vim"
    [ "$($T cat "$W/v.txt")" = "$(printf 'line one\nline two')" ] || fail "vim result: $($T cat "$W/v.txt")"
    HOME=$WORKDIR $T vim -u NONE -i NONE -es -c 'set backupcopy=no writebackup' -c 'normal Goline three' -c 'wq' "$W/v.txt" </dev/null || fail "vim with swap and backup"
    [ "$($T tail -n1 "$W/v.txt")" = "line three" ] || fail "vim by rename: $($T cat "$W/v.txt")"
    pass "vim saves, in place and by rename"
fi

# git: init, add, commit, log and fsck inside the view.
G=$W/repo
$T mkdir "$G" || fail "mkdir repo"
gitc() { HOME=$WORKDIR GIT_CONFIG_NOSYSTEM=1 $T git -C "$G" -c user.name=tester -c user.email=tester@kanso.invalid "$@"; }
gitc init -q || fail "git init"
$T sh -c "printf 'readme\n' > '$G/README'"
gitc add README || fail "git add"
gitc commit -q -m first || fail "git commit"
$T sh -c "printf 'more\n' >> '$G/README'"
gitc commit -q -am second || fail "git commit -a"
[ "$(gitc log --format=%s | tr '\n' ' ')" = "second first " ] || fail "git log: $(gitc log --format=%s)"
gitc fsck --strict >/dev/null 2>&1 || fail "git fsck"
[ -z "$(gitc status --porcelain)" ] || fail "git status: $(gitc status --porcelain)"
pass "git init, add, commit, log, fsck and a clean status"

# --- K3: symbolic links ---------------------------------------------------
$T sh -c "printf 'target text\n' > '$W/t.txt'"
$T ln -s t.txt "$W/l" || fail "ln -s"
[ "$($T readlink "$W/l")" = "t.txt" ] || fail "readlink: $($T readlink "$W/l")"
[ "$($T stat -c %F "$W/l")" = "symbolic link" ] || fail "stat link: $($T stat -c %F "$W/l")"
[ "$($T cat "$W/l")" = "target text" ] || fail "cat through link"
$T ln -s /etc/hostname "$W/abs" || fail "ln -s absolute"
[ "$($T readlink "$W/abs")" = "/etc/hostname" ] || fail "readlink absolute"
kind=$(psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -Atc "SELECT type || ' ' || link_target FROM files WHERE name = 'l'")
[ "$kind" = "symlink t.txt" ] || fail "link row: $kind"
$T rm "$W/l" "$W/abs" || fail "rm link"
[ "$($T cat "$W/t.txt")" = "target text" ] || fail "rm of a link touched its target"
pass "symlinks: ln -s, readlink, stat, cat through, a row with link_target, rm"

# --- K3: extended attributes ----------------------------------------------
python3 -I - "$MNT/tester/Desktop/hello.txt" "$W/t.txt" "$WORKDIR" <<'PYEOF' || fail "xattrs"
import errno, os, struct, sys
hello, t, work = sys.argv[1:4]
CSTR = 0x43535452
def kanso(type_code, payload):
    return struct.pack("<I", type_code) + payload
def expect_err(code, fn, *args):
    codes = code if isinstance(code, tuple) else (code,)
    try:
        fn(*args)
    except OSError as e:
        if e.errno not in codes:
            sys.exit("%s: errno %d, wanted %r" % (fn.__name__, e.errno, codes))
        return
    sys.exit("%s%r succeeded" % (fn.__name__, args))

# A Kanso attribute set in FileTree shows as user.kanso.<name>, typed.
names = os.listxattr(hello)
if "user.kanso.META:note" not in names:
    sys.exit("listxattr: %r" % names)
if os.getxattr(hello, "user.kanso.META:note") != kanso(CSTR, b"keep me"):
    sys.exit("getxattr: %r" % os.getxattr(hello, "user.kanso.META:note"))

# And the reverse: a typed value set from Linux, a name with a slash, and
# a plain user.* name from Linux tools.
os.setxattr(t, "user.kanso.META:email", kanso(CSTR, b"a@b.invalid"))
os.setxattr(t, "user.kanso.dir%\\name", kanso(CSTR, b"slash"))
os.setxattr(t, "user.xdg.origin.url", b"https://example.invalid/")
got = sorted(os.listxattr(t))
want = sorted(["user.kanso.META:email", "user.kanso.dir%\\name", "user.xdg.origin.url"])
if got != want:
    sys.exit("listxattr t: %r" % got)
if os.getxattr(t, "user.xdg.origin.url") != b"https://example.invalid/":
    sys.exit("plain user xattr")

expect_err(errno.EEXIST, os.setxattr, t, "user.kanso.META:email", kanso(CSTR, b"x"), os.XATTR_CREATE)
expect_err(errno.ENODATA, os.setxattr, t, "user.kanso.none", kanso(CSTR, b"x"), os.XATTR_REPLACE)
expect_err(errno.ENODATA, os.getxattr, t, "user.kanso.none")
# The kernel refuses trusted.* from a non-root caller itself (EPERM); a
# namespace that reaches the server answers EOPNOTSUPP.
expect_err((errno.EPERM, errno.EOPNOTSUPP), os.setxattr, t, "trusted.x", b"x")
expect_err(errno.EINVAL, os.setxattr, t, "user.kanso.short", b"ab")
os.removexattr(t, "user.kanso.dir%\\name")
expect_err(errno.ENODATA, os.removexattr, t, "user.kanso.dir%\\name")

# cp --preserve=xattr from a host file carries Kanso attributes in.
src = os.path.join(work, "host.txt")
with open(src, "w") as f:
    f.write("from the host\n")
os.setxattr(src, "user.kanso.BEOS:TYPE", kanso(0x4D494D53, b"text/plain\0"))
dst = os.path.join(os.path.dirname(t), "copied.txt")
import subprocess
subprocess.run(["cp", "--preserve=xattr", src, dst], check=True, timeout=10)
if os.getxattr(dst, "user.kanso.BEOS:TYPE") != kanso(0x4D494D53, b"text/plain\0"):
    sys.exit("cp --preserve=xattr")
PYEOF
rows=$(psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -Atc \
    "SELECT a.name || '=' || a.type_code || '=' || replace(encode(a.value, 'escape'), '\\000', '') FROM file_attributes a JOIN files f ON f.id = a.file_id WHERE f.name IN ('t.txt', 'copied.txt') ORDER BY a.name")
want=$(printf 'BEOS:TYPE=1296649555=text/plain\nMETA:email=1129534546=a@b.invalid\nuser.xdg.origin.url=1380013908=https://example.invalid/')
[ "$rows" = "$want" ] || fail "attribute rows: $rows"
pass "xattrs: Kanso attributes both ways, plain user.*, flags, refusals, cp --preserve=xattr"

rows=$(psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -Atc "SELECT count(*) FROM files WHERE coalesce(blob_uuid, '') <> ''")
blobs=$(find "$WORKDIR/blobs" -name '*.blob' | wc -l)
[ "$rows" = "$blobs" ] || fail "$blobs blobs for $rows files"
pass "every blob belongs to a file ($blobs)"

if unshare -rm true 2>/dev/null; then
    err=$($T unshare -rm cat "$MNT/tester/Desktop/hello.txt" 2>&1) && fail "another mount namespace read: $err"
    echo "$err" | grep -q "Permission denied" || fail "another mount namespace: $err"
    pass "a caller in another mount namespace is refused"
    # A jail sees only its Downloads: kanso-jaild binds that folder from a
    # descriptor opened outside the jail, so the jail's walks start there.
    # Starting in it (cd) and then unsharing does the same here.
    printf 'from the host\n' >"$MNT/tester/Downloads/d.txt" || fail "downloads seed"
    out=$(cd "$MNT/tester/Downloads" && $T unshare -rm sh -c '
        cat d.txt || exit 11
        printf "saved\n" > n.part || exit 12
        mv n.part n.txt || exit 13
        mkdir sub && printf x > sub/y || exit 14
        ls | tr "\n" " "
        cat ../Desktop/hello.txt >/dev/null 2>&1 && exit 21
        ls .. >/dev/null 2>&1 && exit 22
        mv n.txt ../Desktop/n.txt 2>/dev/null && exit 23
        exit 0' 2>&1) || fail "jail-like caller in Downloads: $out (exit $?)"
    echo "$out" | grep -q "from the host" || fail "jail read: $out"
    echo "$out" | grep -q "n.txt" || fail "jail listing: $out"
    [ "$(cat "$MNT/tester/Downloads/n.txt")" = saved ] || fail "jail write not in FileTree"
    rm -rf "$MNT/tester/Downloads/"*
    pass "another mount namespace reaches Downloads only: read, write, rename, mkdir; not the folder above"
    if [ -n "$SHARECHECK" ]; then
        # kanso-jaild's own sequence: clone the folder's mount, then attach
        # it inside a second mount namespace, as the jail reaper does.
        mkdir -p "$WORKDIR/jroot"
        out=$(cd "$MNT/tester/Downloads" && $T unshare -rm "$SHARECHECK" "$WORKDIR/jroot" sh -c '
            printf "kept\n" > j.txt || { echo "step 11"; exit 11; }
            cat j.txt || { echo "step 12"; exit 12; }
            mkdir d && mv j.txt d/j.txt || { echo "step 13"; exit 13; }
            [ "$(ls ..)" = Downloads ] || { echo "step 21"; exit 21; }
            grep " $(pwd -P) " /proc/self/mountinfo | grep -q noexec || { echo "step 22"; exit 22; }
            exit 0' 2>&1) || fail "jaild share sequence: $out (exit $?)"
        echo "$out" | grep -q "kept" || fail "jaild share read: $out"
        [ "$(cat "$MNT/tester/Downloads/d/j.txt")" = kept ] || fail "jaild share write not in FileTree"
        rm -rf "$MNT/tester/Downloads/"*
        pass "kanso-jaild's share: a cloned mount attached in the jail namespace, noexec, Downloads only"
    fi
else
    echo "SKIP: unshare -rm not allowed here"
fi

# Folders list "." and ".." like any Linux folder, and report a link
# count of 1 ("not counted"), so find never takes one for a leaf.
dots=$($T ls -a "$MNT/tester" | head -2 | tr '\n' ' ')
[ "$dots" = ". .. " ] || fail "ls -a dots: $dots"
[ "$(stat -c %h "$MNT/tester")" = 1 ] || fail "folder link count"
[ "$($T python3 -c 'import os,sys; print(len(os.listdir(sys.argv[1])))' "$MNT/tester")" = \
  "$($T ls "$MNT/tester" | wc -l)" ] || fail "listdir hides the dots"
$T find "$MNT/tester" -type d | grep -q "/tester/Desktop$" || fail "find walks subfolders"
pass "folders list . and .., link count 1, find walks them"

df_out=$($T df "$MNT") || fail "df"
pass "statfs answers"

# --- The FileTree socket speaks links too (FileTreeServe.ailang) ---------
# libkanso reaches documents through the socket, never the mount. A link
# made there is a link in the mount, and the reverse.
if [ -n "$SOCKSERVER" ]; then
    [ -x "$SOCKSERVER" ] || fail "missing $SOCKSERVER"
    SOCKNAME="@kanso/filetree-test-$$"
    # The application list Init loads at boot (AppList.ailang): two
    # programs, one with a signature and an icon as kanso-bootattrs leaves
    # them, one with neither. A package's row stays; an old system row goes.
    mkdir -p "$WORKDIR/apps"
    : >"$WORKDIR/apps/alpha"; : >"$WORKDIR/apps/beta"
    python3 -I - "$WORKDIR/apps/alpha" <<'PY' || fail "application attributes"
import os, sys
os.setxattr(sys.argv[1], "user.kanso.BEOS:APP_SIG", b"SMIMapplication/x-vnd.Test-Alpha\0")
os.setxattr(sys.argv[1], "user.kanso.BEOS:ICON", b"NCIVncif\x00\x01\x02\t\n\xff")
PY
    printf 'Productivity\tAlpha\t%s\nProductivity\tBeta\t%s\nPreferences\tAlpha prefs\t%s\nDemos\tRemoved\t%s\n' \
        "$WORKDIR/apps/alpha" "$WORKDIR/apps/beta" "$WORKDIR/apps/alpha" "$WORKDIR/apps/removed" >"$WORKDIR/applications.tab"
    psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -qAtc \
        "INSERT INTO applications (section, name, path, origin) VALUES ('Productivity', 'Zed', '/opt/zed', 'zedpkg'), ('Demos', 'Stale', '/gone', 'system')" \
        || fail "application rows"
    KANSO_APPLIST=$WORKDIR/applications.tab KANSO_FTSRV_NAME=$SOCKNAME "$SOCKSERVER" >"$WORKDIR/sock.log" 2>&1 &
    SOCKPID=$!
    for _ in $(seq 1 50); do
        grep -q "ftsrv: ready" "$WORKDIR/sock.log" && break
        sleep 0.1
    done
    grep -q "ftsrv: ready" "$WORKDIR/sock.log" || { cat "$WORKDIR/sock.log" >&2; fail "socket server start"; }
    # One gate for both doors (FtGate_Who): the same caller in another
    # mount namespace that the mount answers only inside a share is
    # refused outright by the socket.
    if unshare -rm true 2>/dev/null; then
        cat >"$WORKDIR/ask.py" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(b"\0" + sys.argv[1].encode()); s.sendall(b"STAT 1\n")
print(s.recv(100).decode().strip())
PY
        out=$($T python3 -I "$WORKDIR/ask.py" "${SOCKNAME#@}")
        [ "${out#STAT}" != "$out" ] || fail "socket from the host namespace: $out"
        out=$($T unshare -rm python3 -I "$WORKDIR/ask.py" "${SOCKNAME#@}")
        [ "$out" = "ERR permission" ] || fail "socket from another mount namespace: $out"
        pass "one gate: the socket refuses another mount namespace"
    fi
    $T python3 -I - "${SOCKNAME#@}" <<'PY' || fail "socket links"
import socket, sys, time
name = b"\0" + sys.argv[1].encode()
def ask(line, body=b""):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(name)
    s.sendall(line.encode() + b"\n" + body)
    out = b""
    while True:
        b = s.recv(65536)
        if not b: break
        out += b
    s.close()
    return out.decode()
def need(cond, what):
    if not cond:
        print("socket check failed:", what, file=sys.stderr); sys.exit(1)
desk = "/users/tester/Desktop"
r = ask("WALK 0 " + desk); need(r.startswith("ID ") and r != "ID 0\n", "walk desktop: %r" % r)
d = int(r.split()[1])
r = ask("SYMLINK %d 9 lnk" % d, b"hello.txt"); need(r.startswith("ID ") and r != "ID 0\n", "symlink: %r" % r)
l = int(r.split()[1])
r = ask("SYMLINK %d 12 docs" % d, b"../Documents"); need(r.startswith("ID ") and r != "ID 0\n", "symlink dir: %r" % r)
# STAT kind size parent modified created: a new node carries the current
# time, not 0, which a client shows as 1970.
def need_dated(node, head, what):
    r = ask("STAT %d" % node)
    need(r.startswith(head), "%s: %r" % (what, r))
    for t in r.split()[4:6]:
        need(abs(int(t) - time.time()) < 600, "%s has the current time: %r" % (what, r))
    need(len(r.split()) == 6, "%s has both times: %r" % (what, r))
need_dated(l, "STAT link 9 %d " % d, "stat link")
need_dated(d, "STAT dir ", "stat folder")
need(("ENT link %d lnk\n" % l) in ask("LIST %d" % d), "list shows link")
need(ask("WALK 0 %s/lnk" % desk) == "ID %d\n" % l, "walk stops at a last link")
need(ask("WALK 1 %s/lnk" % desk) == "LINK %d hello.txt\n" % len(desk + "/lnk"), "walk follows a last link")
r = ask("WALK 0 %s/docs//x" % desk)
need(r == "LINK %d ../Documents\n" % len(desk + "/docs"), "walk through a middle link: %r" % r)
need(ask("READLINK %d" % l) == "TARGET hello.txt\n", "readlink")
h = int(ask("WALK 1 %s/hello.txt" % desk).split()[1])
need(ask("READLINK %d" % h) == "ERR\n", "readlink of a file")
need(ask("SYMLINK %d 3 bad" % d, b"a\nb") == "ERR\n", "newline target refused")
need(ask("SYMLINK %d 0 bad" % d) == "ERR\n", "empty target refused")
need(ask("SYMLINK %d 3 bad" % d, b"a\0b") == "ERR\n", "NUL target refused")
need(ask("WALK 2 /users") == "ERR\n", "walk follow is 0 or 1")
need(ask("WALK 0 /users/" + "x" * 300) == "ID 0\n", "a long name is no node")
# #28: RESOLVE and MKDIR walk by their own code. 255 bytes is a name, more is not.
need(ask("RESOLVE /users/" + "x" * 300) == "ID 0\n", "resolve: a long name is no node")
need(ask("RESOLVE /users/" + "x" * 3000 + "/y") == "ID 0\n", "resolve: a very long name is no node")
# #32: a folder never goes into itself or a folder inside it.
def mk(parent, n):
    r = ask("MKDIR %d %s" % (parent, n)); need(r.startswith("ID ") and r != "ID 0\n", "mkdir %s: %r" % (n, r)); return int(r.split()[1])
ma = mk(d, "loop-a"); mb = mk(ma, "loop-b"); mc = mk(mb, "loop-c")
need(ask("RENAME %d %d loop-a" % (ma, ma)) == "ERR\n", "a folder into itself refused")
need(ask("RENAME %d %d loop-a" % (ma, mc)) == "ERR\n", "a folder into its grandchild refused")
need(ask("WALK 0 %s/loop-a/loop-b/loop-c" % desk) == "ID %d\n" % mc, "the tree is whole after the refusals")
need(ask("RENAME %d %d loop-a2" % (ma, d)) == "OK\n", "a rename in place works")
need(ask("RENAME %d %d loop-c" % (mc, d)) == "OK\n", "a move up works")
need(ask("WALK 0 %s/loop-c" % desk) == "ID %d\n" % mc, "the moved folder is there")
# #34: a folder with something in it is not deleted.
need(ask("DELETE %d" % ma) == "ERR\n", "delete of a folder that is not empty refused")
for n in (mc, mb, ma):
    need(ask("DELETE %d" % n) == "OK\n", "delete of an empty folder")
PY
    got=$($T readlink "$MNT/tester/Desktop/lnk") || fail "readlink in the mount"
    [ "$got" = "hello.txt" ] || fail "mount readlink: $got"
    pass "the socket shows, walks to, reads and makes links; the mount agrees"

    tree_sql() { psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -qAtc "$1"; }
    # #34: when the row stays, so do the bytes, and the answer is no.
    echo "still here" | $T tee "$MNT/tester/Desktop/stays.txt" >/dev/null || fail "make stays.txt"
    STAYS=$(tree_sql "SELECT id FROM files WHERE name = 'stays.txt'")
    tree_sql "CREATE FUNCTION keep_it() RETURNS trigger LANGUAGE plpgsql AS 'BEGIN IF OLD.id = $STAYS THEN RETURN NULL; END IF; RETURN OLD; END'; CREATE TRIGGER keep_it BEFORE DELETE ON files FOR EACH ROW EXECUTE FUNCTION keep_it()"
    got=$($T python3 -I -c 'import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.connect("\0" + sys.argv[1]); s.sendall(("DELETE %s\n" % sys.argv[2]).encode()); print(s.recv(100).decode().strip())' "${SOCKNAME#@}" "$STAYS")
    tree_sql "DROP TRIGGER keep_it ON files; DROP FUNCTION keep_it()"
    [ "$got" = ERR ] || fail "delete that removed no row answered $got"
    [ "$($T cat "$MNT/tester/Desktop/stays.txt")" = "still here" ] || fail "a failed delete took the file's bytes"
    $T rm "$MNT/tester/Desktop/stays.txt" || fail "rm stays.txt"
    pass "a delete that fails keeps the file's bytes"

    # #27: a name that grows past 255 bytes is not listed; its neighbours are.
    echo x | $T tee "$MNT/tester/Desktop/names.txt" >/dev/null || fail "make names.txt"
    tree_sql "INSERT INTO file_attributes SELECT id, n, 1, 'v'::bytea FROM files, unnest(ARRAY[repeat('%', 250), repeat('/', 2000), 'a%b', repeat('n', 244)]) n WHERE files.name = 'names.txt'"
    $T python3 -I -c 'import os, sys
got = sorted(os.listxattr(sys.argv[1])); want = sorted(["user.kanso.a%%b", "user.kanso." + "n" * 244])
sys.exit(0 if got == want else "listxattr: %r" % [g[:40] for g in got])' "$MNT/tester/Desktop/names.txt" || fail "long attribute names"
    $T rm "$MNT/tester/Desktop/names.txt" || fail "rm names.txt"
    pass "attribute names that do not fit are left out"

    # A folder carries the time a name in it was made, renamed or removed,
    # whoever did it; the mount shows that time too.
    folder_sql() { psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -qAtc "$1"; }
    DESK_ID=$(folder_sql "SELECT d.id FROM files d JOIN files u ON u.id = d.parent_id WHERE d.name = 'Desktop' AND u.name = 'tester'")
    dated() { # <what> <command...>: the command gives the Desktop a new date
        local what=$1 age; shift
        folder_sql "UPDATE files SET modified_at = 1000 WHERE id = $DESK_ID"
        "$@" || fail "folder date: $what failed"
        age=$(folder_sql "SELECT abs(extract(epoch FROM now())::bigint - modified_at) FROM files WHERE id = $DESK_ID")
        [ "$age" -lt 60 ] || fail "folder date after $what: $age seconds off"
        age=$(( $(date +%s) - $($T stat -c %Y "$MNT/tester/Desktop") ))
        [ "${age#-}" -lt 60 ] || fail "folder date in the mount after $what: $age seconds off"
    }
    dated "a new folder" $T mkdir "$MNT/tester/Desktop/dated"
    dated "a new file" $T touch "$MNT/tester/Desktop/dated.txt"
    dated "a rename" $T mv "$MNT/tester/Desktop/dated.txt" "$MNT/tester/Desktop/dated2.txt"
    dated "a move out" $T mv "$MNT/tester/Desktop/dated2.txt" "$MNT/tester/Desktop/dated/"
    dated "a move in" $T mv "$MNT/tester/Desktop/dated/dated2.txt" "$MNT/tester/Desktop/"
    dated "a removed file" $T rm "$MNT/tester/Desktop/dated2.txt"
    dated "a removed folder" $T rmdir "$MNT/tester/Desktop/dated"
    pass "a folder's date follows its names"

    grep -q "applications 3" "$WORKDIR/sock.log" || { cat "$WORKDIR/sock.log" >&2; fail "application list load"; }
    $T python3 -I - "${SOCKNAME#@}" "$WORKDIR/apps" <<'PY' || fail "APPS"
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(b"\0" + sys.argv[1].encode()); s.sendall(b"APPS\n")
out = b""
while True:
    b = s.recv(65536)
    if not b: break
    out += b
head, _, body = out.partition(b"\n")
assert head.startswith(b"APPS "), head
assert int(head.split()[1]) == len(body), (head, len(body))
rows = []
while body:
    line, _, body = body.partition(b"\n")
    section, name, path, sig, size = line.decode().split("\t")
    icon, body = body[:int(size)], body[int(size):]
    rows.append((section, name, path, sig, icon))
d = sys.argv[2]
want = [
    ("Productivity", "Alpha", d + "/alpha", "application/x-vnd.Test-Alpha", b"ncif\x00\x01\x02\t\n\xff"),
    ("Productivity", "Beta", d + "/beta", "", b""),
    ("Productivity", "Zed", "/opt/zed", "", b""),
    ("Preferences", "Alpha prefs", d + "/alpha", "application/x-vnd.Test-Alpha", b"ncif\x00\x01\x02\t\n\xff"),
]
assert rows == want, rows
PY
    pass "APPS: Init's list with signatures and icons, a package's row, no stale row, one reply"

    # --- kanso-dev: DEV MODE by password (Accounts.ailang, tools/kanso-dev) -
    # A stand-in for PID 1's account gate runs kanso-accounts on each
    # connection, stdin and stdout the connection, as AccountGate.ailang does.
    if [ -n "$ACCOUNTS" ] && [ -n "$DEVCMD" ]; then
        psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -qAtc \
            "UPDATE users SET is_admin = false; INSERT INTO users (username, password_hash, is_admin) VALUES ('devtester', crypt('devpass', gen_salt('bf')), true) ON CONFLICT (username) DO UPDATE SET password_hash = EXCLUDED.password_hash, is_admin = true" \
            || fail "dev account"
        echo devtester >"$WORKDIR/session-user"
        cat >"$WORKDIR/gate.py" <<'PY'
import os, socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(b"\0" + sys.argv[1].encode()); s.listen(4)
print("ready", flush=True)
while True:
    c, _ = s.accept()
    if os.fork() == 0:
        os.dup2(c.fileno(), 0); os.dup2(c.fileno(), 1)
        os.execv(sys.argv[2], [sys.argv[2]])
    c.close()
    os.wait()
PY
        GATE="kanso/accounts-test-$$"
        KANSO_SESSION_FILE=$WORKDIR/session-user KANSO_PG_HOST=127.0.0.1 KANSO_PG_PORT=$PORT \
            KANSO_PG_DB=kanso KANSO_DEV_DIR=$WORKDIR/devdir KANSO_TOOLS_DIR=$WORKDIR/toolsdir \
            python3 -I "$WORKDIR/gate.py" "$GATE" "$ACCOUNTS" >"$WORKDIR/gate.log" 2>&1 &
        GATEPID=$!
        for _ in $(seq 1 50); do grep -q ready "$WORKDIR/gate.log" && break; sleep 0.1; done
        printf '#!/bin/sh\necho "$1" >>"%s"\n' "$WORKDIR/setup-ran" >"$WORKDIR/setup.sh"
        chmod +x "$WORKDIR/setup.sh"
        echo "root=/dev/vda quiet" >"$WORKDIR/devcmdline"
        dev() {
            KANSO_ACCOUNTS_SOCKET=$GATE KANSO_HOME_SETUP=$WORKDIR/setup.sh \
                KANSO_CMDLINE=$WORKDIR/devcmdline KANSO_DEV_DIR=$WORKDIR/devdir \
                $T "$DEVCMD" "$@"
        }
        me=$(id -un)
        echo wrong | dev on >/dev/null 2>&1 && fail "kanso-dev on with a wrong password"
        [ ! -e "$WORKDIR/devdir/devtester" ] || fail "a wrong password left the marker"
        [ ! -e "$WORKDIR/setup-ran" ] || fail "a refused switch ran home setup"
        echo devpass | dev on >"$WORKDIR/dev.out" 2>&1 || { cat "$WORKDIR/dev.out" "$WORKDIR/gate.log" >&2; fail "kanso-dev on"; }
        [ "$(cat "$WORKDIR/devdir/devtester")" = on ] || fail "kanso-dev on left no marker"
        [ "$(cat "$WORKDIR/setup-ran")" = "$me" ] || fail "kanso-dev on did not run home setup"
        grep -q "bypass FileTree" "$WORKDIR/dev.out" || fail "kanso-dev on does not say what it does"
        echo devpass | dev off >/dev/null 2>&1 || fail "kanso-dev off"
        [ ! -e "$WORKDIR/devdir/devtester" ] || fail "kanso-dev off left the marker"
        # Only the chair: another signed-in account is refused, password or not.
        psql -h 127.0.0.1 -p "$PORT" -U "$USER_NAME" -d kanso -qAtc \
            "INSERT INTO users (username, password_hash, is_admin) VALUES ('devguest', crypt('guestpass', gen_salt('bf')), false) ON CONFLICT (username) DO NOTHING" \
            || fail "guest account"
        echo devguest >"$WORKDIR/session-user"
        echo guestpass | dev on >/dev/null 2>&1 && fail "kanso-dev on for an account that is not the admin"
        [ ! -e "$WORKDIR/devdir/devguest" ] || fail "the guest got a marker"
        # kanso-tools uses the same gate and the same chair check.
        if [ -n "$TOOLSCMD" ]; then
            echo devtester >"$WORKDIR/session-user"
            : >"$WORKDIR/setup-ran"
            tools() {
                KANSO_ACCOUNTS_SOCKET=$GATE KANSO_HOME_SETUP=$WORKDIR/setup.sh \
                    KANSO_CMDLINE=$WORKDIR/devcmdline KANSO_TOOLS_DIR=$WORKDIR/toolsdir \
                    $T "$TOOLSCMD" "$@"
            }
            echo wrong | tools on >/dev/null 2>&1 && fail "kanso-tools on with a wrong password"
            [ ! -e "$WORKDIR/toolsdir/devtester" ] || fail "a wrong password left the tools marker"
            [ ! -s "$WORKDIR/setup-ran" ] || fail "a refused tools switch ran home setup"
            echo devpass | tools on >"$WORKDIR/tools.out" 2>&1 || { cat "$WORKDIR/tools.out" "$WORKDIR/gate.log" >&2; fail "kanso-tools on"; }
            [ "$(cat "$WORKDIR/toolsdir/devtester")" = on ] || fail "kanso-tools on left no marker"
            [ "$(cat "$WORKDIR/setup-ran")" = "$me" ] || fail "kanso-tools on did not run home setup"
            grep -q "outside FileTree" "$WORKDIR/tools.out" || fail "kanso-tools on does not say what it does"
            echo devpass | tools off >/dev/null 2>&1 || fail "kanso-tools off"
            [ ! -e "$WORKDIR/toolsdir/devtester" ] || fail "kanso-tools off left the marker"
            echo devguest >"$WORKDIR/session-user"
            echo guestpass | tools on >/dev/null 2>&1 && fail "kanso-tools on for an account that is not the admin"
            [ ! -e "$WORKDIR/toolsdir/devguest" ] || fail "the guest got a tools marker"
            pass "kanso-tools: the admin's password switches the marker both ways; wrong password and other accounts refused"
        fi
        kill "$GATEPID" 2>/dev/null; wait "$GATEPID" 2>/dev/null
        pass "kanso-dev: the admin's password switches the marker both ways; wrong password and other accounts refused"
    fi

    # K4: a change made through the socket shows in the mount at once,
    # inside the kernel's one-second cache: each check first warms the
    # cache through the mount.
    D="$MNT/tester/Desktop"
    printf 'short\n' >"$D/k4.txt" || fail "k4 create"
    printf 'x\n' >"$D/k4-gone.txt" || fail "k4 create gone"
    printf 'y\n' >"$D/k4-old.txt" || fail "k4 create old"
    stat "$D/k4.txt" "$D/k4-gone.txt" "$D/k4-old.txt" >/dev/null || fail "k4 warm"
    cat "$D/k4.txt" >/dev/null
    ls "$D" >/dev/null
    $T python3 -I - "${SOCKNAME#@}" <<'PY' || fail "k4 socket changes"
import socket, sys
name = b"\0" + sys.argv[1].encode()
def ask(line, body=b""):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(name); s.sendall(line.encode() + b"\n" + body); out = b""
    while True:
        b = s.recv(65536)
        if not b: break
        out += b
    return out.decode()
desk = "/users/tester/Desktop"
def idof(p):
    r = ask("WALK 0 " + p); assert r.startswith("ID ") and r != "ID 0\n", (p, r)
    return int(r.split()[1])
body = b"a much longer body than before\n"
assert ask("WRITE %d %d" % (idof(desk + "/k4.txt"), len(body)), body) == "OK\n"
assert ask("DELETE %d" % idof(desk + "/k4-gone.txt")) == "OK\n"
assert ask("RENAME %d %d k4-new.txt" % (idof(desk + "/k4-old.txt"), idof(desk))) == "OK\n"
PY
    got=$(cat "$D/k4.txt")
    [ "$got" = "a much longer body than before" ] || fail "k4: the mount read stale bytes: $got"
    [ ! -e "$D/k4-gone.txt" ] || fail "k4: a name removed through the socket still shows"
    [ ! -e "$D/k4-old.txt" ] && [ -e "$D/k4-new.txt" ] || fail "k4: a rename through the socket does not show"
    rm -f "$D/k4.txt" "$D/k4-new.txt"
    pass "K4: socket writes, removals and renames show in the mount at once"
    # The change counter libkanso keeps answers by: reads leave it, a
    # change through either door moves that door's slot before its reply.
    $T python3 -I - "${SOCKNAME#@}" "$KANSO_FTGEN" "$D" <<'PY' || fail "change counter"
import os, socket, struct, sys
name = b"\0" + sys.argv[1].encode()
def ask(line, body=b""):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(name); s.sendall(line.encode() + b"\n" + body); out = b""
    while True:
        b = s.recv(65536)
        if not b: break
        out += b
    return out.decode()
def gen():
    with open(sys.argv[2], "rb") as f:
        return struct.unpack("<QQ", f.read(16))
desk = "/users/tester/Desktop"
start = gen()
ask("WALK 0 " + desk); ask("STAT 1"); ask("WALK 0 " + desk + "/nothing-here")
os.stat(sys.argv[3]); os.listdir(sys.argv[3])
assert gen() == start, ("reads moved the counter", start, gen())
r = ask("MKDIR %s gen-probe" % ask("WALK 0 " + desk).split()[1])
assert r.startswith("ID "), r
after = gen()
assert after[0] == start[0] + 1 and after[1] == start[1], ("socket change", start, after)
with open(os.path.join(sys.argv[3], "gen-probe", "f"), "w") as f:
    f.write("x")
moved = gen()
assert moved[0] == after[0] and moved[1] > after[1], ("mount change", after, moved)
PY
    rm -rf "$D/gen-probe"
    [ "$(stat -c %a "$KANSO_FTGEN")" = 640 ] || fail "counter mode $(stat -c %a "$KANSO_FTGEN")"
    pass "change counter: reads leave it, socket and mount changes move their slot"
    $T cmp "$MNT/tester/Desktop/lnk" "$MNT/tester/Desktop/hello.txt" || fail "read through a socket-made link"
    [ -d "$MNT/tester/Desktop/docs/" ] || fail "folder link in the mount"
    $T rm "$MNT/tester/Desktop/lnk" "$MNT/tester/Desktop/docs" || fail "rm socket links"
    kill -9 "$SOCKPID" 2>/dev/null; SOCKPID=""
fi

fusermount3 -u "$MNT" || fail "unmount"
for _ in $(seq 1 50); do
    kill -0 "$SRVPID" 2>/dev/null || break
    sleep 0.1
done
kill -0 "$SRVPID" 2>/dev/null && fail "server still running after unmount"
SRVPID=""
pass "the server exits when its mount goes away"

echo "ALL FTK TESTS PASSED"
