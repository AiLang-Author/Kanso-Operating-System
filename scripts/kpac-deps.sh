#!/bin/sh
# One generator for every .kpac producer.
#
# Reads each ELF in a stage. A DT_NEEDED name that the base image provides,
# or that this package itself carries, is not a requirement. The package
# carries it when a file's DT_SONAME is that name, or a file or symlink
# is named that (the loader opens the name). Anything left over is an
# error: phase 1 still bundles those libraries, so a miss means the
# package would not run.
#
# A shared object is provided only when it is public. Private copies are
# marked by path: anything under usr/lib/kanso, a --private-dir, or a
# lib/ directory that is not the public lib, usr/lib, lib64, or usr/lib64.
#
# The container stores an operator and a version on every resolvable.
# A SONAME has no version of its own, so a require is ">= 0" and a
# provide is "= 0". The SONAME is the identity.
#
# usage: kpac-deps.sh --stage DIR [--base FILE] [--append META]
#                     [--readelf PATH] [--private-dir REL]...
set -eu

STAGE=
BASE=${KANSO_BASE_PROVIDES:-}
APPEND=
READELF=${READELF:-}
PRIV=

while [ $# -gt 0 ]; do
	case "$1" in
	--stage) STAGE=$2; shift 2 ;;
	--base) BASE=$2; shift 2 ;;
	--append) APPEND=$2; shift 2 ;;
	--readelf) READELF=$2; shift 2 ;;
	--private-dir) PRIV="$PRIV $2"; shift 2 ;;
	-h|--help)
		sed -n '2,20p' "$0"
		exit 0
		;;
	*) echo "kpac-deps: unknown argument $1" >&2; exit 2 ;;
	esac
done

[ -n "$STAGE" ] && [ -d "$STAGE" ] || {
	echo "kpac-deps: --stage must be a directory" >&2
	exit 2
}
if [ -z "$BASE" ]; then
	for c in \
		"$HOME/kanso-br/images/base-provides-2026.4.txt" \
		"$HOME/kanso-br/target/usr/share/kanso/base-provides"
	do
		if [ -f "$c" ]; then
			BASE=$c
			break
		fi
	done
fi
[ -n "$BASE" ] && [ -f "$BASE" ] || {
	echo "kpac-deps: base-provides not found (set KANSO_BASE_PROVIDES)" >&2
	exit 1
}
if [ -z "$READELF" ]; then
	if [ -x "$HOME/kanso-br/host/bin/x86_64-buildroot-linux-gnu-readelf" ]; then
		READELF=$HOME/kanso-br/host/bin/x86_64-buildroot-linux-gnu-readelf
	else
		READELF=$(command -v readelf || true)
	fi
fi
[ -n "$READELF" ] && [ -x "$READELF" ] || {
	echo "kpac-deps: readelf not found" >&2
	exit 1
}

lines=$(STAGE="$STAGE" BASE="$BASE" READELF="$READELF" PRIV="$PRIV" python3 - << 'PY'
import os, subprocess, sys

stage = os.environ["STAGE"]
base_path = os.environ["BASE"]
readelf = os.environ["READELF"]
private_dirs = [p.strip("/") for p in os.environ.get("PRIV", "").split() if p.strip()]
public_lib = {"lib", "usr/lib", "lib64", "usr/lib64"}

base = set()
with open(base_path) as fh:
    for line in fh:
        line = line.strip()
        if line.startswith("so:"):
            base.add(line[3:])

def is_private(rel):
    rel = rel.strip("/")
    # App modules and per-app trees (ardour, kasen, plugins). A public
    # library does not live under usr/lib/kanso.
    if rel == "usr/lib/kanso" or rel.startswith("usr/lib/kanso/"):
        return True
    for directory in private_dirs:
        if rel == directory or rel.startswith(directory + "/"):
            return True
    parent = os.path.dirname(rel)
    if os.path.basename(parent) in ("lib", "lib64") and parent not in public_lib:
        return True
    return False

def elf_notes(path):
    try:
        with open(path, "rb") as fh:
            if fh.read(4) != b"\x7fELF":
                return None
    except OSError:
        return None
    proc = subprocess.run([readelf, "-d", path], capture_output=True, text=True)
    if proc.returncode != 0:
        return [], None
    needed = []
    soname = None
    for line in proc.stdout.splitlines():
        if "Shared library:" in line or "Library soname:" in line:
            i = line.find("[")
            j = line.find("]", i + 1)
            if i < 0 or j <= i:
                continue
            name = line[i + 1:j]
            if "Library soname:" in line:
                soname = name
            else:
                needed.append(name)
    return needed, soname

sonames = {}
names_here = set()
elfs = []
for dirpath, dirnames, filenames in os.walk(stage):
    for name in filenames:
        full = os.path.join(dirpath, name)
        # A symlink's own name is what the loader opens for DT_NEEDED.
        if os.path.islink(full):
            names_here.add(name)
            continue
        if not os.path.isfile(full):
            continue
        notes = elf_notes(full)
        if notes is None:
            continue
        needed, soname = notes
        rel = os.path.relpath(full, stage)
        elfs.append((rel, needed))
        names_here.add(name)
        if soname:
            sonames.setdefault(soname, []).append(rel)
            names_here.add(soname)

missing = False
for rel, needed in elfs:
    for name in needed:
        if name in base or name in names_here:
            continue
        print("kpac-deps: %s needs %s, which is not in the base image or this package"
              % (rel, name), file=sys.stderr)
        missing = True
if missing:
    sys.exit(1)

provides = []
for soname, paths in sonames.items():
    if any(not is_private(path) for path in paths):
        provides.append("provides so:%s = 0" % soname)
for line in sorted(provides):
    print(line)
PY
) || exit 1

if [ -n "$lines" ]; then
	if [ -n "$APPEND" ]; then
		printf '%s\n' "$lines" >> "$APPEND"
	else
		printf '%s\n' "$lines"
	fi
fi
