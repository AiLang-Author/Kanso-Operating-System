#!/usr/bin/env python3
# Repack an application against the Part 3 library packages.
#
# Drops every bundled file whose name or DT_SONAME a library package
# provides, and the Qt plug-ins and libbglstub.so (they have no SONAME).
# Each remaining ELF gets a RUNPATH: $ORIGIN for a private library that
# stays in the package, and /usr/lib/kanso/lib/<package>/lib for a
# DT_NEEDED a library package provides. No LD_LIBRARY_PATH.
# The package version gains a -1 revision. Nothing is signed.

import glob
import os
import re
import shutil
import stat
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KPAC = os.environ.get(
    "KPAC", os.path.join(ROOT, "build/src/kanso/tools/kpac/kpac"))
PATCHELF = os.environ.get(
    "PATCHELF", os.path.expanduser("~/kanso-br/host/bin/patchelf"))
READELF = os.environ.get("READELF", "/usr/bin/readelf")
BASE = os.environ.get(
    "KANSO_BASE_PROVIDES",
    os.path.expanduser("~/kanso-br/images/base-provides-2026.4.txt"))
PHASE1 = os.path.expanduser("~/kanso-kpac-out/deps-phase1")
LIBDIR = os.path.expanduser("~/kanso-kpac-out/repack-2026.4/lib")
OUT = os.path.expanduser("~/kanso-kpac-out/repack-2026.4")
PORTS = os.environ.get("KANSO_PORTS", os.path.expanduser("~/Kanso-Ports"))
STAGE = os.path.join(OUT, ".stage")
DEPS = os.path.join(ROOT, "scripts/kpac-deps.sh")

# Plug-ins have no SONAME. bglstub is a preload, also with no SONAME.
EXTRA = {
    "libqhaiku.so",
    "libqhaikustyle.so",
    "libqgif.so",
    "libqico.so",
    "libqjpeg.so",
    "libqsqlite.so",
    "libqcertonlybackend.so",
    "libqopensslbackend.so",
    "libqsvg.so",
    "libqsvgicon.so",
    "libqwebp.so",
    "libbglstub.so",
}

# Source relative to Kanso-Ports, and the path inside the package.
LAUNCHERS = {
    "telegram-desktop": (
        "net-im/telegram-desktop/kanso/launcher.c",
        "usr/bin/Telegram",
    ),
    "libreoffice": (
        "app-office/libreoffice/kanso/launcher.c",
        "usr/bin/LibreOffice",
    ),
}

# Plug-in packages and the preload stub are not DT_NEEDED, so the
# dependency tool does not record them. The app still needs them.
EXTRA_REQUIRES = {
    "telegram-desktop": [
        "bglstub >= 1.0.0",
        "qt6-imageformats >= 6.10.3",
    ],
    "libreoffice": [
        "bglstub >= 1.0.0",
    ],
}

APPS = [
    "drumku",
    "namku",
    "kasen",
    "namp",
    "ardour",
    "telegram-desktop",
    "libreoffice",
]


def die(msg):
    sys.exit("kpac-repack-app: " + msg)


def run(cmd, **kwargs):
    proc = subprocess.run(cmd, **kwargs)
    if proc.returncode != 0:
        die("command failed (%d): %s" % (proc.returncode, " ".join(cmd)))
    return proc


def capture(cmd):
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        die("command failed (%d): %s" % (proc.returncode, " ".join(cmd)))
    return proc.stdout


def versioned_of(name, sonames):
    """True when name is SONAME or SONAME plus .digits (a real file next to the symlink)."""
    for soname in sonames:
        if name == soname:
            return True
        prefix = soname + "."
        if not name.startswith(prefix):
            continue
        rest = name[len(prefix):]
        if rest and all(c.isdigit() or c == "." for c in rest) and ".." not in rest:
            return True
    return False


def drop_name(name, sonames):
    return name in EXTRA or versioned_of(name, sonames)


def load_base():
    names = set()
    with open(BASE) as fh:
        for line in fh:
            line = line.strip()
            if line.startswith("so:"):
                names.add(line[3:])
    return names


def kpac_info(path):
    return capture([KPAC, "info", path]).splitlines()


def header_of(lines):
    fields = lines[0].split("\t")
    if len(fields) < 6 or fields[0] != "kpac":
        die("unexpected info header: %s" % lines[0])
    return fields[2], fields[3], fields[4], fields[5]


def load_repo():
    """so name -> /usr/lib/kanso/lib/<package>/lib"""
    found = {}
    packages = sorted(
        name for name in os.listdir(LIBDIR) if name.endswith(".kpac"))
    if len(packages) != 34:
        die("expected 34 library packages, found %d" % len(packages))
    for filename in packages:
        lines = kpac_info(os.path.join(LIBDIR, filename))
        name, _version, _arch, _summary = header_of(lines)
        libdir = "/usr/lib/kanso/lib/%s/lib" % name
        for line in lines:
            if not line.startswith("provides\tso:"):
                continue
            soname = line.split("\t", 2)[1][3:]
            previous = found.get(soname)
            if previous is not None and previous != libdir:
                die("%s provided by %s and %s" % (soname, previous, libdir))
            found[soname] = libdir
    if not found:
        die("library packages provide no SONAMEs")
    print("repo sonames %d" % len(found), flush=True)
    return found


def elf_dyn(path):
    """Return (needed, soname, runpath, rpath) or None when path is not an ELF."""
    try:
        with open(path, "rb") as fh:
            if fh.read(4) != b"\x7fELF":
                return None
    except OSError:
        return None
    proc = subprocess.run(
        [READELF, "-d", path], capture_output=True, text=True)
    if proc.returncode != 0:
        return [], None, None, None
    needed = []
    soname = None
    runpath = None
    rpath = None
    for line in proc.stdout.splitlines():
        i = line.find("[")
        j = line.find("]", i + 1) if i >= 0 else -1
        if i < 0 or j <= i:
            continue
        value = line[i + 1:j]
        if "Shared library:" in line:
            needed.append(value)
        elif "Library soname:" in line:
            soname = value
        elif "(RUNPATH)" in line:
            runpath = value
        elif "(RPATH)" in line:
            rpath = value
    return needed, soname, runpath, rpath


def walk_files(stage):
    found = []
    for dirpath, _dirnames, filenames in os.walk(stage):
        for name in filenames:
            found.append(os.path.join(dirpath, name))
    return found


def remove_dangling(stage):
    removed = 0
    for path in walk_files(stage):
        if not os.path.islink(path):
            continue
        target = os.readlink(path)
        if os.path.isabs(target):
            continue
        resolved = os.path.normpath(
            os.path.join(os.path.dirname(path), target))
        if not os.path.lexists(resolved):
            os.remove(path)
            removed += 1
    return removed


def remove_empty_dirs(stage):
    for dirpath, dirnames, filenames in os.walk(stage, topdown=False):
        if dirpath == stage:
            continue
        if not dirnames and not filenames and not os.listdir(dirpath):
            os.rmdir(dirpath)


def origin_entry(elf_dir, lib_path):
    rel = os.path.relpath(os.path.dirname(lib_path), elf_dir)
    rel = rel.replace(os.sep, "/")
    if rel == ".":
        return "$ORIGIN"
    return "$ORIGIN/" + rel


def choose_private(paths, elf_dir, old_dirs):
    for path in paths:
        if os.path.dirname(path) in old_dirs:
            return path
    best = None
    best_key = None
    for path in paths:
        rel = os.path.relpath(os.path.dirname(path), elf_dir)
        key = (rel.count(".."), len(rel))
        if best is None or key < best_key:
            best = path
            best_key = key
    return best


def resolve_origin(entry, elf_dir):
    if not entry.startswith("$ORIGIN"):
        return None
    rest = entry[len("$ORIGIN"):]
    if rest.startswith("/"):
        rest = rest[1:]
    if rest == "":
        return elf_dir
    return os.path.normpath(os.path.join(elf_dir, rest))


def old_dirs_of(runpath, rpath, elf_dir):
    text = runpath or rpath or ""
    dirs = []
    for entry in text.split(":"):
        if not entry:
            continue
        resolved = resolve_origin(entry, elf_dir)
        if resolved:
            dirs.append(resolved)
    return dirs


def rpath_for(path, needed, runpath, rpath, sonames, base, index):
    elf_dir = os.path.dirname(path)
    old_dirs = old_dirs_of(runpath, rpath, elf_dir)
    parts = []
    seen = set()

    def add(entry):
        if entry and entry not in seen:
            seen.add(entry)
            parts.append(entry)

    for name in needed:
        if name in base:
            continue
        if name in sonames:
            add(sonames[name])
            continue
        paths = index.get(name) or []
        paths = [item for item in paths if os.path.lexists(item)]
        if not paths:
            continue
        chosen = choose_private(paths, elf_dir, old_dirs)
        add(origin_entry(elf_dir, chosen))
    return ":".join(parts)


def apply_rpath(path, new, old_runpath, old_rpath):
    mode = os.stat(path).st_mode & 0o777
    current = old_runpath or ""
    if new == current and not old_rpath:
        return False
    if new:
        run([PATCHELF, "--set-rpath", new, path])
    elif old_runpath or old_rpath:
        run([PATCHELF, "--remove-rpath", path])
    else:
        return False
    os.chmod(path, mode)
    _needed, _soname, got, still_rpath = elf_dyn(path)
    if still_rpath:
        die("RPATH remains on %s" % path)
    if (got or "") != new:
        die("RUNPATH of %s is %s, wanted %s" % (path, got, new))
    return True


def strip_ld_library_path(stage):
    changed = []
    for path in walk_files(stage):
        if os.path.islink(path):
            continue
        try:
            with open(path, "rb") as fh:
                data = fh.read(4096)
                if data.startswith(b"\x7fELF") or b"\0" in data:
                    continue
                if b"LD_LIBRARY_PATH" not in data:
                    rest = fh.read()
                    data = data + rest
                else:
                    data = data + fh.read()
        except OSError:
            continue
        if b"LD_LIBRARY_PATH" not in data or b"\0" in data[:512]:
            continue
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError:
            continue
        lines = text.splitlines(keepends=True)
        out = []
        hit = False
        for line in lines:
            body = line.strip()
            if (body.startswith("export LD_LIBRARY_PATH=")
                    or body.startswith("LD_LIBRARY_PATH=")):
                hit = True
                continue
            out.append(line)
        if not hit:
            continue
        mode = os.stat(path).st_mode & 0o777
        with open(path, "w", newline="") as fh:
            fh.write("".join(out))
        os.chmod(path, mode)
        changed.append(os.path.relpath(path, stage))
    return changed


def glibc_ok(path):
    text = capture([READELF, "-V", path])
    for major, minor in re.findall(r"GLIBC_(\d+)\.(\d+)", text):
        if (int(major), int(minor)) > (2, 38):
            return False
    needed, _soname, _runpath, _rpath = elf_dyn(path)
    return needed == ["libc.so.6"]


def compile_launcher(src, dest):
    compilers = [os.environ.get("CC", "gcc")]
    alt = os.path.expanduser(
        "~/kanso-br/host/bin/x86_64-buildroot-linux-gnu-gcc")
    if os.path.isfile(alt) and alt not in compilers:
        compilers.append(alt)
    last = None
    for gcc in compilers:
        proc = subprocess.run([gcc, "-O2", "-o", dest, src])
        if proc.returncode != 0:
            last = gcc
            continue
        if glibc_ok(dest):
            os.chmod(dest, 0o755)
            print("launcher %s via %s" % (os.path.basename(dest), gcc),
                  flush=True)
            return
        last = gcc
    die("launcher %s needs newer than GLIBC 2.38 (last %s)" % (dest, last))


def install_launcher(name, stage):
    spec = LAUNCHERS.get(name)
    if spec is None:
        return None
    rel_src, rel_dest = spec
    src = os.path.join(PORTS, rel_src)
    if not os.path.isfile(src):
        die("launcher source missing: %s" % src)
    built = os.path.join(OUT, ".launchers", os.path.basename(rel_dest))
    os.makedirs(os.path.dirname(built), exist_ok=True)
    compile_launcher(src, built)
    dest = os.path.join(stage, rel_dest)
    if not os.path.isfile(dest):
        die("package has no %s" % rel_dest)
    shutil.copyfile(built, dest)
    os.chmod(dest, 0o755)
    return rel_dest


def network_of(archive):
    text = capture([KPAC, "info", "--human", archive])
    for line in text.splitlines():
        if line.startswith("Network:"):
            value = line.split(":", 1)[1].strip()
            if value in ("yes", "no"):
                return value
    die("no Network line in %s" % archive)


def attr_meta(line):
    """Info prints text as text and binary as hex:<hex>. Create wants hex only."""
    fields = line.split("\t")
    if len(fields) != 5 or fields[0] != "attr":
        die("bad attr line")
    value = fields[4]
    if value.startswith("hex:"):
        raw = value[4:]
        if (len(raw) % 2 != 0
                or any(c not in "0123456789abcdef" for c in raw)):
            die("bad attr hex for %s" % fields[2])
        fields[4] = raw
    else:
        fields[4] = value.encode("utf-8").hex()
    return "\t".join(fields)


def write_meta(archive, stage, meta_path, repo_file):
    lines = kpac_info(archive)
    name, version, arch, summary = header_of(lines)
    revised = version + "-1"
    applets = [line for line in lines if line.startswith("applet\t")]
    attrs = [attr_meta(line) for line in lines if line.startswith("attr\t")]
    with open(meta_path, "w") as fh:
        fh.write("name %s\n" % name)
        fh.write("version %s\n" % revised)
        fh.write("architecture %s\n" % arch)
        fh.write("summary %s\n" % summary)
        fh.write("net %s\n" % network_of(archive))
        fh.write("provides %s = %s\n" % (name, revised))
        fh.write("requires kanso_base >= 2026.4\n")
        for line in applets:
            fh.write(line + "\n")
        for line in attrs:
            fh.write(line + "\n")
        for extra in EXTRA_REQUIRES.get(name, []):
            fh.write("requires %s\n" % extra)
    run([
        DEPS, "--stage", stage, "--append", meta_path, "--base", BASE,
        "--readelf", READELF, "--repo-provides", repo_file,
    ])
    return name, revised, applets, len(attrs)


def find_phase1(name):
    matches = sorted(glob.glob(
        os.path.join(PHASE1, name + "-*-x86_64.kpac")))
    matches = [
        path for path in matches
        if os.path.basename(path).startswith(name + "-")
        and "-1-x86_64.kpac" not in os.path.basename(path)
    ]
    # 1.0.0-1 would be excluded. The phase-1 names do not use a revision.
    exact = []
    for path in matches:
        base = os.path.basename(path)[: -len("-x86_64.kpac")]
        version = base[len(name) + 1:]
        if "-" in version:
            continue
        exact.append(path)
    if len(exact) != 1:
        die("expected one phase-1 package for %s, found %s" % (name, exact))
    return exact[0]


def index_names(stage):
    found = {}
    for path in walk_files(stage):
        found.setdefault(os.path.basename(path), []).append(path)
    return found


def drop_unused_mp3lame(stage, needed_names):
    if any(name.startswith("libmp3lame") for name in needed_names):
        return []
    removed = []
    for path in walk_files(stage):
        base = os.path.basename(path)
        if base == "libmp3lame.so" or base.startswith("libmp3lame.so."):
            os.remove(path)
            removed.append(base)
    return removed


def repack_one(name, sonames, base, repo_file):
    archive = find_phase1(name)
    print("repack %s" % os.path.basename(archive), flush=True)
    free = shutil.disk_usage(OUT).free
    if free < 3 * 1024 * 1024 * 1024:
        die("less than 3G free (%d)" % free)
    if os.path.isdir(STAGE):
        shutil.rmtree(STAGE)
    os.makedirs(STAGE)
    run([KPAC, "extract", "--dest", STAGE, archive])

    dropped = []
    for path in walk_files(STAGE):
        if drop_name(os.path.basename(path), sonames):
            os.remove(path)
            dropped.append(os.path.basename(path))
    dangling = remove_dangling(STAGE)

    elves = []
    soname_dropped = []
    for path in walk_files(STAGE):
        if os.path.islink(path):
            continue
        dyn = elf_dyn(path)
        if dyn is None:
            continue
        needed, soname, runpath, rpath = dyn
        if soname and soname in sonames:
            os.remove(path)
            soname_dropped.append(os.path.basename(path))
            continue
        elves.append((path, needed, runpath, rpath))
    dangling += remove_dangling(STAGE)

    needed_names = set()
    for _path, needed, _runpath, _rpath in elves:
        needed_names.update(needed)
    lame = drop_unused_mp3lame(STAGE, needed_names)
    if lame:
        dangling += remove_dangling(STAGE)
        elves = [
            row for row in elves
            if os.path.isfile(row[0])
        ]

    index = index_names(STAGE)
    patched = 0
    for path, needed, runpath, rpath in elves:
        if not os.path.isfile(path):
            continue
        new = rpath_for(path, needed, runpath, rpath, sonames, base, index)
        if apply_rpath(path, new, runpath, rpath):
            patched += 1

    scripts = strip_ld_library_path(STAGE)
    launcher = install_launcher(name, STAGE)
    remove_empty_dirs(STAGE)

    meta_path = os.path.join(OUT, ".meta")
    pkg, revised, applets, attr_n = write_meta(
        archive, STAGE, meta_path, repo_file)
    out = os.path.join(OUT, "%s-%s-x86_64.kpac" % (pkg, revised))
    if os.path.exists(out):
        os.remove(out)
    run([KPAC, "create", "--stage", STAGE, "--meta", meta_path, "--output", out])
    check_archive(out, pkg, revised, sonames, applets, attr_n)
    shutil.rmtree(STAGE)
    if os.path.exists(meta_path):
        os.remove(meta_path)
    print(
        "packed %s dropped %d soname-named %d dangling %d "
        "patchelf %d scripts %s launcher %s"
        % (os.path.basename(out), len(dropped), len(soname_dropped),
           dangling, patched, ",".join(scripts) or "-", launcher or "-"),
        flush=True)
    if lame:
        print("  dropped unused %s" % " ".join(lame), flush=True)
    info = kpac_info(out)
    for line in info:
        if line.startswith("requires\t"):
            print("  %s" % line, flush=True)
    return out


def check_archive(out, name, version, sonames, applets, attr_n):
    lines = kpac_info(out)
    got_name, got_version, _arch, _summary = header_of(lines)
    if got_name != name or got_version != version:
        die("created %s is %s %s" % (out, got_name, got_version))
    if "signature\tabsent" not in lines:
        die("signature line missing on %s" % out)
    got_applets = [line for line in lines if line.startswith("applet\t")]
    if got_applets != applets:
        die("applets changed for %s" % name)
    got_attrs = sum(1 for line in lines if line.startswith("attr\t"))
    if got_attrs != attr_n:
        die("attr count %d, wanted %d for %s" % (got_attrs, attr_n, name))
    bad = []
    for line in lines:
        if not line.startswith("member\t"):
            continue
        fields = line.split("\t")
        if len(fields) < 6:
            continue
        base = os.path.basename(fields[5])
        if drop_name(base, sonames):
            bad.append(fields[5])
    if bad:
        die("still bundles %s" % ", ".join(bad[:8]))


def main():
    for tool in (KPAC, PATCHELF, READELF, BASE, DEPS):
        if not os.path.exists(tool):
            die("missing %s" % tool)
    if not os.path.isdir(LIBDIR) or not os.path.isdir(PHASE1):
        die("phase-1 packages or library packages are missing")
    os.makedirs(OUT, exist_ok=True)
    wanted = sys.argv[1:] or APPS
    for name in wanted:
        if name not in APPS:
            die("unknown app %s" % name)
    sonames = load_repo()
    base = load_base()
    repo_file = os.path.join(OUT, ".repo-provides")
    with open(repo_file, "w") as fh:
        for soname in sorted(sonames):
            fh.write("so:%s\n" % soname)
    for name in wanted:
        repack_one(name, sonames, base, repo_file)
    print("ok", flush=True)


if __name__ == "__main__":
    main()
