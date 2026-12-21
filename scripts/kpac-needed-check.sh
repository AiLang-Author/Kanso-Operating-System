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
import atexit, os, re, shutil, subprocess, sys, tempfile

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
# lib_by_name is the same archives keyed by package name. A require can
# name the package (gcc14-runtime) when the base image already has the
# SONAME, so the so: key alone never selects the newer file.
lib_paths = {}
lib_by_name = {}
for filename, (name, kind, requires, provides, members, files) in parsed.items():
    if kind != "lib":
        continue
    lib_by_name[name] = (os.path.join(directory, filename), members)
    for soname in provides:
        if soname.startswith("so:"):
            lib_paths.setdefault(soname[3:], []).append(
                (os.path.join(directory, filename), members))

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

# The image's dynamic linker is a base library. base-provides does not
# name it. Symbol versions for it are read from the target tree.
INTERP = {"ld-linux-x86-64.so.2"}
TARGET = os.environ.get("KANSO_TARGET", os.path.expanduser("~/kanso-br/target"))
file_re = re.compile(r"File:\s+(\S+)")
ver_re = re.compile(r"Name:\s+(\S+)")

def in_base(soname):
    return soname in base or soname in INTERP

def version_needs(blob):
    proc = subprocess.run([readelf, "-V", blob], capture_output=True, text=True)
    if proc.returncode != 0:
        return None
    needs = []
    current = None
    in_need = False
    for line in proc.stdout.splitlines():
        if "Version needs section" in line:
            in_need = True
            current = None
            continue
        if not in_need:
            continue
        if "File:" in line:
            match = file_re.search(line)
            current = match.group(1) if match else None
            continue
        if current is None or "Name:" not in line:
            continue
        match = ver_re.search(line)
        if match:
            needs.append((current, match.group(1)))
    return needs

def version_defs(blob):
    proc = subprocess.run([readelf, "-V", blob], capture_output=True, text=True)
    if proc.returncode != 0:
        return None
    defs = set()
    in_def = False
    for line in proc.stdout.splitlines():
        if "Version definition section" in line:
            in_def = True
            continue
        if "Version needs section" in line:
            break
        if not in_def or "Name:" not in line:
            continue
        match = ver_re.search(line)
        if match:
            defs.add(match.group(1))
    return defs

def index_target(root):
    found = {}
    if not os.path.isdir(root):
        print("kpac-needed-check: target tree missing %s" % root, file=sys.stderr)
        sys.exit(2)
    wanted = set(base)
    wanted.update(INTERP)
    for dirpath, _dirnames, filenames in os.walk(root):
        for fn in filenames:
            if fn not in wanted:
                continue
            path = os.path.join(dirpath, fn)
            if os.path.isfile(path):
                found.setdefault(fn, path)
    return found

target_files = index_target(TARGET)
def_cache = {}
lib_cache = {}
lib_tmp = tempfile.mkdtemp(prefix="kpac-needed-lib-")
atexit.register(lambda: shutil.rmtree(lib_tmp, ignore_errors=True))

def defs_of(path):
    real = os.path.realpath(path)
    if real not in def_cache:
        got = version_defs(real)
        if got is None:
            print("kpac-needed-check: readelf -V failed %s" % real, file=sys.stderr)
            sys.exit(1)
        def_cache[real] = got
    return def_cache[real]

def lib_file(archive, member):
    key = (archive, member)
    if key in lib_cache:
        return lib_cache[key]
    out = os.path.join(lib_tmp, "%d" % len(lib_cache))
    proc = subprocess.run(
        [kpac, "extract", "--member", member, "--output", out, archive],
        capture_output=True, text=True)
    if proc.returncode != 0 or not os.path.isfile(out):
        lib_cache[key] = None
        return None
    lib_cache[key] = out
    return out

def locate(soname, entries, origin, stage, members, requires):
    """The file the loader would open, or the base file when RUNPATH misses."""
    for entry in entries:
        if entry == "":
            continue
        directory_path = expand(entry, origin)
        candidate = norm(directory_path + "/" + soname)
        stage_path = os.path.join(stage, candidate)
        if candidate in members and os.path.isfile(stage_path):
            return stage_path
        # RUNPATH names a library package this package requires. That
        # copy is the one the loader opens, including when the base
        # image has an older library of the same SONAME.
        for req in requires:
            if req.startswith("so:"):
                continue
            got = lib_by_name.get(req)
            if got is None:
                continue
            archive, lib_members = got
            if candidate not in lib_members:
                continue
            found = lib_file(archive, candidate)
            if found:
                return found
        if ("so:" + soname) not in requires:
            continue
        for archive, lib_members in lib_paths.get(soname, []):
            if candidate in lib_members:
                found = lib_file(archive, candidate)
                if found:
                    return found
    if in_base(soname):
        return target_files.get(soname)
    return None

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
versions = []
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
                origin = "/" + norm(os.path.dirname(rel))
                entries = search.split(":") if search else []
                if needed:
                    elfs += 1
                    for soname in needed:
                        located = locate(
                            soname, entries, origin, stage, members, requires)
                        hit = located is not None or in_base(soname)
                        if not hit:
                            for entry in entries:
                                if entry == "":
                                    continue
                                candidate = norm(
                                    expand(entry, origin) + "/" + soname)
                                if candidate in members:
                                    hit = True
                                    break
                        if not hit:
                            missing.append((name, rel, soname))
                needs = version_needs(full)
                if needs is None:
                    print("kpac-needed-check: readelf -V failed %s %s" % (
                        filename, full), file=sys.stderr)
                    sys.exit(1)
                for lib, ver in needs:
                    located = locate(
                        lib, entries, origin, stage, members, requires)
                    if located is None or ver not in defs_of(located):
                        versions.append((name, rel, lib, ver))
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
else:
    print("unresolved: none")
if versions:
    for name, rel, lib, ver in versions:
        print("%s %s: %s lacks %s" % (name, rel, lib, ver))
else:
    print("symbol versions: none")
if missing or versions:
    sys.exit(1)
PY
