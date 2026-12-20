#!/bin/sh
# Post-fakeroot hook. $1 is the image tree with its final owners.
# Writes the shared libraries that tree ships, plus kanso_base.
# The version comes from the image's own os-release.
set -eu

TARGET_DIR=${1:?target dir}
VERSION=$(sed -n 's/^VERSION_ID=//p' "$TARGET_DIR/usr/lib/os-release" | tr -d '"')
[ -n "$VERSION" ] || {
	echo "write-base-provides: no VERSION_ID in usr/lib/os-release" >&2
	exit 1
}

READELF=${READELF:-}
if [ -z "$READELF" ] && [ -n "${HOST_DIR:-}" ]; then
	for c in "$HOST_DIR"/bin/*-readelf; do
		if [ -x "$c" ]; then
			READELF=$c
			break
		fi
	done
fi
if [ -z "$READELF" ]; then
	READELF=$(command -v readelf || true)
fi
[ -n "$READELF" ] && [ -x "$READELF" ] || {
	echo "write-base-provides: readelf not found" >&2
	exit 1
}

out=$(mktemp)
trap 'rm -f "$out"' EXIT

TARGET_DIR="$TARGET_DIR" READELF="$READELF" VERSION="$VERSION" python3 - "$out" << 'PY'
import os, subprocess, sys

target = os.environ["TARGET_DIR"]
readelf = os.environ["READELF"]
version = os.environ["VERSION"]
dest = sys.argv[1]

roots = []
for rel in ("lib", "lib64", "usr/lib", "usr/local/qt6/lib"):
    path = os.path.join(target, rel)
    if os.path.exists(path):
        roots.append(path)
skip = os.path.join(target, "usr/lib/kanso/apps")

sonames = set()

def consider(path):
    try:
        with open(path, "rb") as fh:
            if fh.read(4) != b"\x7fELF":
                return
    except OSError:
        return
    proc = subprocess.run([readelf, "-d", path],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        return
    for line in proc.stdout.splitlines():
        if "Library soname:" not in line:
            continue
        i = line.find("[")
        j = line.find("]", i + 1)
        if i < 0 or j <= i:
            continue
        # A plug-in such as gawk's filefuncs.so has a SONAME that does
        # not start with lib. A library does. This is not a name list.
        name = line[i + 1:j]
        if name.startswith("lib"):
            sonames.add(name)

for root in roots:
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        if dirpath == skip or dirpath.startswith(skip + os.sep):
            dirnames[:] = []
            continue
        # Do not walk into the app-module tree from a parent.
        kept = []
        for name in dirnames:
            child = os.path.join(dirpath, name)
            if child == skip:
                continue
            kept.append(name)
        dirnames[:] = kept
        for name in filenames:
            full = os.path.join(dirpath, name)
            if os.path.islink(full):
                continue
            consider(full)

lines = ["kanso_base = " + version]
lines.extend("so:" + name for name in sorted(sonames))
with open(dest, "w") as fh:
    fh.write("\n".join(lines) + "\n")
print("write-base-provides: %d provides" % (len(lines) - 1), file=sys.stderr)
PY

install -d -m 0755 "$TARGET_DIR/usr/share/kanso"
install -m 0644 "$out" "$TARGET_DIR/usr/share/kanso/base-provides"

if [ -n "${BINARIES_DIR:-}" ]; then
	install -m 0644 "$out" "$BINARIES_DIR/base-provides-$VERSION.txt"
	echo "write-base-provides: $BINARIES_DIR/base-provides-$VERSION.txt"
fi
echo "write-base-provides: $TARGET_DIR/usr/share/kanso/base-provides"
