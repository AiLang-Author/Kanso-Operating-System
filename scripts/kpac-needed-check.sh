#!/bin/sh
# Check that every ELF in a directory of .kpac files can load its DT_NEEDED
# libraries. Each name must resolve through that object's own RUNPATH
# (RPATH, when RUNPATH is absent) to a file in the same archive, a file
# in a library package this package requires, or a SONAME in base-provides.
#
# usage: kpac-needed-check.sh <base-provides> <dir>
set -eu

BASE=${1:?base-provides}
DIR=${2:?directory of .kpac}
KPAC=${KPAC:-kpac}
READELF=${READELF:-readelf}
command -v "$KPAC" >/dev/null 2>&1 || KPAC=/usr/local/bin/kpac
[ -x "$KPAC" ] || KPAC=$HOME/kanso-wt/main/build/src/kanso/tools/kpac/kpac
case "$KPAC" in
/*) ;;
*) KPAC=$(command -v "$KPAC") ;;
esac
found=$(command -v "$READELF" || true)
if [ -n "$found" ]; then
	READELF=$found
fi
[ -x "$READELF" ] || READELF=/usr/bin/readelf
[ -f "$BASE" ] && [ -d "$DIR" ] && [ -x "$KPAC" ] && [ -x "$READELF" ] || {
	echo "kpac-needed-check: base file, package directory, kpac and readelf are required" >&2
	exit 2
}

BASE="$BASE" DIR="$DIR" KPAC="$KPAC" READELF="$READELF" python3 - << 'PY'
import os, re, shutil, subprocess, sys, tempfile

base_path = os.environ["BASE"]
directory = os.environ["DIR"]
kpac = os.environ["KPAC"]
readelf = os.environ["READELF"]

base = set()
with open(base_path) as fh:
    for line in fh:
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("so:"):
            base.add(line[3:])

packages = sorted(
    name for name in os.listdir(directory)
    if name.endswith(".kpac") and os.path.isfile(os.path.join(directory, name))
)

def info(path):
    proc = subprocess.run([kpac, "info", path], capture_output=True, text=True)
    if proc.returncode != 0:
        print("kpac-needed-check: info failed for %s" % path, file=sys.stderr)
        print(proc.stderr, file=sys.stderr)
        sys.exit(1)
    return proc.stdout.splitlines()

def parse(lines):
    name = None
    kind = "app"
    requires = set()
    provides = set()
    members = set()
    files = []
    for line in lines:
        fields = line.split("\t")
        if fields[0] == "kpac" and len(fields) >= 3:
            name = fields[2]
            continue
        if fields[0] == "kind" and len(fields) >= 2:
            kind = fields[1].strip() or "app"
            continue
        if len(fields) >= 2 and fields[0] in ("requires", "provides"):
            if fields[0] == "requires":
                requires.add(fields[1])
            else:
                provides.add(fields[1])
            continue
        if len(fields) >= 6 and fields[0] == "member" and fields[1] in (
                "file", "symlink"):
            path = fields[5]
            members.add(path)
            if fields[1] == "file":
                try:
                    mode = int(fields[2], 8)
                    size = int(fields[3])
                except ValueError:
                    continue
                files.append((path, mode, size))
    if not name:
        print("kpac-needed-check: no package name", file=sys.stderr)
        sys.exit(1)
    return name, kind, requires, provides, members, files

parsed = {}
for filename in packages:
    path = os.path.join(directory, filename)
    parsed[filename] = parse(info(path))

# Library package member paths, keyed by the SONAME they provide.
lib_paths = {}
for filename, (name, kind, requires, provides, members, files) in parsed.items():
    if kind != "lib":
        continue
    for soname in provides:
        if soname.startswith("so:"):
            lib_paths.setdefault(soname[3:], []).append((name, members))

def norm(path):
    parts = []
    for piece in path.split("/"):
        if piece == "" or piece == ".":
            continue
        if piece == "..":
            if parts:
                parts.pop()
            continue
        parts.append(piece)
    return "/".join(parts)

def expand(entry, origin):
    text = entry.replace("${ORIGIN}", origin).replace("$ORIGIN", origin)
    if not text.startswith("/"):
        text = origin + "/" + text
    return norm(text)

needed_re = re.compile(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]")
run_re = re.compile(r"\(RUNPATH\)\s+Library runpath: \[([^\]]*)\]")
rpath_re = re.compile(r"\(RPATH\)\s+Library rpath: \[([^\]]*)\]")

def dynamic(blob):
    proc = subprocess.run([readelf, "-d", blob], capture_output=True, text=True)
    if proc.returncode != 0:
        return None
    needed = []
    runpath = None
    rpath = None
    for line in proc.stdout.splitlines():
        match = needed_re.search(line)
        if match:
            needed.append(match.group(1))
            continue
        match = run_re.search(line)
        if match:
            runpath = match.group(1)
            continue
        match = rpath_re.search(line)
        if match:
            rpath = match.group(1)
    search = runpath if runpath is not None else rpath
    return needed, search

SHOW = {
    "telegram-desktop", "libreoffice", "drumku", "namku", "kasen",
    "namp", "ardour",
}

def free_ok():
    st = os.statvfs("/tmp")
    return st.f_bavail * st.f_frsize >= 2 * 1024 * 1024 * 1024

def worth(path, mode, size):
    if size < 4:
        return False
    base_name = os.path.basename(path)
    if ".so" in base_name or base_name.endswith(".bin"):
        return True
    if "." not in base_name:
        return True
    if mode & 0o111:
        return True
    return False

def extract_members(archive, stage, files):
    """Tree extract stores package attributes. A large icon does not fit
    in an ext4 xattr block, so fall back to the ELF members only."""
    for rel, mode, size in files:
        if not worth(rel, mode, size):
            continue
        out = os.path.join(stage, rel)
        parent = os.path.dirname(out)
        if parent:
            os.makedirs(parent, exist_ok=True)
        proc = subprocess.run(
            [kpac, "extract", "--member", rel, "--output", out, archive],
            capture_output=True, text=True)
        if proc.returncode != 0:
            print("kpac-needed-check: extract failed %s %s" % (archive, rel),
                  file=sys.stderr)
            print(proc.stderr, file=sys.stderr)
            return False
    return True
missing = []
shown = []
elfs = 0
for filename, (name, kind, requires, provides, members, files) in parsed.items():
    archive = os.path.join(directory, filename)
    print("check %s" % name, flush=True)
    if not free_ok():
        print("kpac-needed-check: less than 2G free", file=sys.stderr)
        sys.exit(1)
    stage = tempfile.mkdtemp(prefix="kpac-needed-")
    try:
        proc = subprocess.run(
            [kpac, "extract", "--dest", stage, archive],
            capture_output=True, text=True)
        if proc.returncode != 0:
            shutil.rmtree(stage, ignore_errors=True)
            os.makedirs(stage)
            print("fallback %s" % name, flush=True)
            if not extract_members(archive, stage, files):
                sys.exit(1)
        for dirpath, _dirnames, filenames in os.walk(stage):
            for fname in filenames:
                full = os.path.join(dirpath, fname)
                if os.path.islink(full):
                    continue
                try:
                    with open(full, "rb") as fh:
                        magic = fh.read(4)
                except OSError:
                    continue
                if magic != b"\x7fELF":
                    continue
                found_dyn = dynamic(full)
                if found_dyn is None:
                    print("kpac-needed-check: readelf failed %s %s" % (
                        filename, full), file=sys.stderr)
                    sys.exit(1)
                needed, search = found_dyn
                rel = os.path.relpath(full, stage)
                if name in SHOW:
                    shown.append((name, rel, search if search else "-"))
                if not needed:
                    continue
                elfs += 1
                origin = "/" + norm(os.path.dirname(rel))
                entries = search.split(":") if search else []
                for soname in needed:
                    hit = False
                    for entry in entries:
                        if entry == "":
                            continue
                        directory_path = expand(entry, origin)
                        candidate = norm(directory_path + "/" + soname)
                        if candidate in members:
                            hit = True
                            break
                        if ("so:" + soname) not in requires:
                            continue
                        for _lib_name, lib_members in lib_paths.get(soname, []):
                            if candidate in lib_members:
                                hit = True
                                break
                        if hit:
                            break
                    if not hit and soname in base:
                        hit = True
                    if not hit:
                        missing.append((name, rel, soname))
    finally:
        shutil.rmtree(stage, ignore_errors=True)

runpath_out = os.environ.get("KPAC_NEEDED_RUNPATH")
if runpath_out:
    with open(runpath_out, "w") as fh:
        for name, rel, search in shown:
            fh.write("%s\t%s\t%s\n" % (name, rel, search))

print("packages %d" % len(packages))
print("elfs %d" % elfs)
if missing:
    print("unresolved:")
    for name, rel, soname in missing:
        print("  %s %s needs %s" % (name, rel, soname))
    sys.exit(1)
print("unresolved: none")
PY
