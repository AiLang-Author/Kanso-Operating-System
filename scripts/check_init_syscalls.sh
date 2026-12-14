#!/bin/sh
# INIT-002: every SYS_* number in src/kanso/init/Syscalls.ailang must match
# the x86-64 table. ARM64 is not checked (INIT-011).
set -eu
cd "$(dirname "$0")/.."
src=src/kanso/init/Syscalls.ailang
tbl=src/linux-upstream/arch/x86/entry/syscalls/syscall_64.tbl
# Without a checkout of the submodule, read the table at the commit the
# superproject pins, from the submodule's git data.
if [ ! -f "$tbl" ]; then
    pin=$(git ls-tree HEAD src/linux-upstream 2>/dev/null | awk '{print $3}')
    mod=$(git rev-parse --git-common-dir 2>/dev/null)/modules/src/linux-upstream
    tmp=$(mktemp)
    trap 'rm -f "$tmp"' EXIT
    if [ -n "$pin" ] && git --git-dir="$mod" show \
        "$pin:arch/x86/entry/syscalls/syscall_64.tbl" >"$tmp" 2>/dev/null; then
        tbl=$tmp
    fi
fi
if [ ! -s "$tbl" ]; then
    echo "syscall table missing: check out src/linux-upstream" >&2
    exit 1
fi
if [ ! -f "$src" ]; then
    echo "missing $src" >&2
    exit 1
fi
python3 - "$src" "$tbl" <<'PY'
import re, sys
src, tbl_path = sys.argv[1], sys.argv[2]
text = open(src).read()
pool = re.search(r"FixedPool\.RkSys \{([^}]*)\}", text, re.S)
if not pool:
    sys.exit("RkSys pool not found")
pairs = re.findall(r'"(SYS_[A-Z0-9_]+)"\s*:\s*Initialize\s*=\s*(\d+)', pool.group(1))
if not pairs:
    sys.exit("no SYS_* entries")
tbl = {}
for line in open(tbl_path):
    line = line.split("#", 1)[0].strip()
    if not line:
        continue
    parts = line.split()
    if len(parts) < 3:
        continue
    num, abi, name = parts[0], parts[1], parts[2]
    if abi in ("common", "64"):
        tbl[name] = int(num)
errors = 0
seen = set()
for macro, num_s in pairs:
    num = int(num_s)
    name = macro[4:].lower()
    seen.add(name)
    got = tbl.get(name)
    if got is None:
        print(f"missing in tbl: {name}")
        errors += 1
    elif got != num:
        print(f"mismatch {name}: source {num} tbl {got}")
        errors += 1
for line in text.splitlines():
    m = re.match(r"//\s+(\d+)\s+([a-z0-9_]+)\s*$", line)
    if not m:
        continue
    num, name = int(m.group(1)), m.group(2)
    got = tbl.get(name)
    if got is None or got != num:
        print(f"anchor mismatch {name}: comment {num} tbl {got}")
        errors += 1
    if name not in seen:
        print(f"anchor {name} has no SYS_ entry")
        errors += 1
if errors:
    sys.exit(1)
print(f"ok {len(pairs)} syscalls")
PY
