#!/bin/sh
# One generator for every .kpac producer.
#
# Reads each ELF in a stage. A DT_NEEDED name that the base image provides
# is not recorded. A name listed in --repo-provides (the library packages)
# becomes "requires so:<name> >= 0". A name this package itself carries is
# not a requirement. The package carries it when a file's DT_SONAME is
# that name, or a file or symlink is named that (the loader opens the
# name). Anything left over is an error: it is still bundled, so a miss
# means the package would not run.
#
# An app must not bundle a library a library package provides. A file
# outside usr/lib/kanso/lib/<package>/ whose name or DT_SONAME is in
# --repo-provides is an error.
#
# A shared object is provided only when it is public. A DT_SONAME under
# usr/lib/kanso/lib/<package>/ is public. Every other file under
# usr/lib/kanso stays private, as does a --private-dir, or a lib/
# directory that is not the public lib, usr/lib, lib64, or usr/lib64.
#
# The container stores an operator and a version on every resolvable.
# A SONAME has no version of its own, so a require is ">= 0" and a
# provide is "= 0". The SONAME is the identity.
#
# usage: kpac-deps.sh --stage DIR [--base FILE] [--append META]
#                     [--readelf PATH] [--repo-provides FILE]
#                     [--private-dir REL]...
set -eu

STAGE=
BASE=${KANSO_BASE_PROVIDES:-}
APPEND=
READELF=${READELF:-}
PRIV=
REPO=${KANSO_REPO_PROVIDES:-}

while [ $# -gt 0 ]; do
	case "$1" in
	--stage) STAGE=$2; shift 2 ;;
	--base) BASE=$2; shift 2 ;;
	--append) APPEND=$2; shift 2 ;;
	--readelf) READELF=$2; shift 2 ;;
	--repo-provides) REPO=$2; shift 2 ;;
	--private-dir) PRIV="$PRIV $2"; shift 2 ;;
	-h|--help)
		sed -n '2,27p' "$0"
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
if [ -n "$REPO" ] && [ ! -f "$REPO" ]; then
	echo "kpac-deps: --repo-provides is not a file" >&2
	exit 2
fi

lines=$(STAGE="$STAGE" BASE="$BASE" READELF="$READELF" PRIV="$PRIV" REPO="$REPO" python3 - << 'PY'
import os, subprocess, sys

stage = os.environ["STAGE"]
base_path = os.environ["BASE"]
readelf = os.environ["READELF"]
private_dirs = [p.strip("/") for p in os.environ.get("PRIV", "").split() if p.strip()]
repo_path = os.environ.get("REPO", "")
public_lib = {"lib", "usr/lib", "lib64", "usr/lib64"}

def load_so(path, repo_file):
    # Base lists are "so:<name>" lines. A repo file is that, or the
    # "provides so:<name> = 0" lines this tool writes. A requires line
    # is not a library the repo provides.
    names = set()
    with open(path) as fh:
        for line in fh:
            raw = line.strip()
            if not raw or raw.startswith("#"):
                continue
            parts = raw.replace("\t", " ").split()
            if not parts:
                continue
            tokens = []
            if parts[0].startswith("so:"):
                tokens = [parts[0]]
            elif repo_file and parts[0] == "provides":
                tokens = parts[1:]
            for token in tokens:
                if token.startswith("so:"):
                    names.add(token[3:])
    return names

base = load_so(base_path, False)
repo = load_so(repo_path, True) if repo_path else set()

def is_public_lib(rel):
    # usr/lib/kanso/lib/<package>/<file...>. The package name is one
    # component. The shared directory itself is not a library.
    parts = rel.strip("/").split("/")
    if len(parts) < 6 or parts[0:4] != ["usr", "lib", "kanso", "lib"]:
        return False
    return parts[4] not in ("", ".", "..")

def is_private(rel):
    rel = rel.strip("/")
    if is_public_lib(rel):
        return False
    # App modules and per-app trees (ardour, kasen, plugins).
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
entries = []
elfs = []
for dirpath, dirnames, filenames in os.walk(stage):
    for name in filenames:
        full = os.path.join(dirpath, name)
        rel = os.path.relpath(full, stage)
        # A symlink's own name is what the loader opens for DT_NEEDED.
        if os.path.islink(full):
            names_here.add(name)
            entries.append((rel, name))
            continue
        if not os.path.isfile(full):
            continue
        notes = elf_notes(full)
        if notes is None:
            continue
        needed, soname = notes
        elfs.append((rel, needed))
        names_here.add(name)
        entries.append((rel, name))
        if soname:
            sonames.setdefault(soname, []).append(rel)
            names_here.add(soname)

# A copy outside the library-package folder is bundling. The library
# package is what provides it, so the app records a requirement instead.
bundled = False
seen = set()
if repo:
    reported = []
    for soname, paths in sonames.items():
        if soname not in repo:
            continue
        for path in paths:
            if not is_public_lib(path):
                reported.append((path, soname))
    for rel, name in entries:
        if name in repo and not is_public_lib(rel):
            reported.append((rel, name))
    for path, name in reported:
        key = (path, name)
        if key in seen:
            continue
        seen.add(key)
        print("kpac-deps: %s bundles %s, which a library package provides"
              % (path, name), file=sys.stderr)
        bundled = True
if bundled:
    sys.exit(1)

requires = set()
missing = False
# The dynamic linker is the base image's interpreter. base-provides
# does not list it, and no library package ships a second one.
interp = {"ld-linux-x86-64.so.2"}
for rel, needed in elfs:
    for name in needed:
        if name in base or name in names_here or name in interp:
            continue
        if name in repo:
            requires.add(name)
            continue
        print("kpac-deps: %s needs %s, which is not in the base image or this package"
              % (rel, name), file=sys.stderr)
        missing = True
if missing:
    sys.exit(1)

out = []
for soname, paths in sonames.items():
    if any(not is_private(path) for path in paths):
        out.append("provides so:%s = 0" % soname)
for name in requires:
    out.append("requires so:%s >= 0" % name)
for line in sorted(out):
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
