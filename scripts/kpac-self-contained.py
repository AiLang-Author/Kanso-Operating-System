#!/usr/bin/env python3
"""Make a staged app package find its own libraries.

usage: scripts/kpac-self-contained.py STAGE [--base ROOT] [--check]

For every ELF file under STAGE, each NEEDED library is looked up in the
package first. RUNPATH becomes $ORIGIN plus the $ORIGIN-relative folders
that hold those libraries, so the package loads with no LD_LIBRARY_PATH
and no path from the build machine. A NEEDED name the package does not
ship must be in the base system (ROOT, default ~/kanso-br/target: lib,
lib64, usr/lib). Anything else is reported and the exit code is 1.

--check changes nothing: it reports files whose RUNPATH escapes the
package (a path that does not exist in the package), package libraries a
file needs but its RUNPATH does not reach, base libraries that lack a
symbol version a file needs (GLIBCXX_3.4.33 from GCC 13's libstdc++),
NEEDED names nothing provides, and ELF files built by a compiler other
than the Kanso GCC major version (13 for 2027: the toolchain, read from
$KANSO_CC, default ~/kanso-br/host/bin/x86_64-buildroot-linux-gnu-gcc).
Any GCC of that major version passes; clang and other GCC versions do not.
A stripped file with no .comment is judged by its symbol versions alone.

Needs patchelf (default ~/kanso-br/host/bin/patchelf, or $PATCHELF) and
readelf.
"""
import os
import subprocess
import sys

BASE_DIRS = ("lib", "lib64", "usr/lib")


def is_elf(path):
    try:
        with open(path, "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def dynamic(path):
    """NEEDED names and RUNPATH entries of one ELF file."""
    out = subprocess.run(["readelf", "-d", path], capture_output=True,
                         text=True).stdout
    needed, runpath = [], []
    for line in out.splitlines():
        if "(NEEDED)" in line:
            needed.append(line.split("[", 1)[1].rstrip("]"))
        elif "(RUNPATH)" in line or "(RPATH)" in line:
            runpath = line.split("[", 1)[1].rstrip("]").split(":")
    return needed, runpath


def library_names(stage):
    """Library file name -> folders in the package that hold it."""
    names = {}
    for top, _dirs, files in os.walk(stage):
        for name in files:
            if ".so" not in name:
                continue
            full = os.path.join(top, name)
            if os.path.islink(full) or is_elf(full):
                names.setdefault(name, set()).add(top)
    return names


def version_needs(path):
    """Library name -> version names this file needs from it (readelf -V)."""
    out = subprocess.run(["readelf", "-V", "-W", path], capture_output=True,
                         text=True).stdout
    needs, current, inside = {}, None, False
    for line in out.splitlines():
        if line.startswith("Version needs section"):
            inside = True
            continue
        if inside and line.startswith("Version") and "needs" not in line:
            inside = False
        if not inside:
            continue
        if "File:" in line:
            current = line.split("File:", 1)[1].split()[0]
            needs.setdefault(current, set())
        elif "Name:" in line and current is not None:
            needs[current].add(line.split("Name:", 1)[1].split()[0])
    return needs


_DEFINED = {}


def version_defs(path):
    """Version names a library defines (readelf -V), cached."""
    if path not in _DEFINED:
        out = subprocess.run(["readelf", "-V", "-W", path], capture_output=True,
                             text=True).stdout
        names, inside = set(), False
        for line in out.splitlines():
            if line.startswith("Version definition section"):
                inside = True
                continue
            if inside and line.startswith("Version"):
                inside = False
            if inside and "Name:" in line:
                names.add(line.split("Name:", 1)[1].split()[0])
        _DEFINED[path] = names
    return _DEFINED[path]


def compilers(path):
    """Compiler lines of one ELF file's .comment section."""
    out = subprocess.run(["readelf", "-p", ".comment", path],
                         capture_output=True, text=True).stdout
    found = set()
    for line in out.splitlines():
        if "]" not in line:
            continue
        text = line.split("]", 1)[1].strip()
        if text.startswith("GCC:") or "clang" in text:
            found.add(text)
    return found


def gcc_major(line):
    """13 from 'GCC: (Buildroot 2024.02) 13.2.0'; None for other compilers."""
    if not line.startswith("GCC:"):
        return None
    import re
    found = re.search(r"(\d+)\.\d+(?:\.\d+)?", line.rsplit(")", 1)[-1])
    return found.group(1) if found else None


def toolchain_compiler(cc):
    """The .comment line the Kanso toolchain writes: compile an empty unit."""
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        obj = os.path.join(tmp, "probe.o")
        made = subprocess.run([cc, "-c", "-x", "c", "-", "-o", obj],
                              input="int kpac_probe;\n", text=True,
                              capture_output=True)
        if made.returncode != 0:
            return None
        lines = sorted(c for c in compilers(obj) if c.startswith("GCC:"))
    return lines[0] if lines else None


def base_path(root, name):
    for sub in BASE_DIRS:
        full = os.path.join(root, sub, name)
        if os.path.exists(full):
            return os.path.realpath(full)
    return None


def base_names(root):
    found = set()
    for sub in BASE_DIRS:
        top = os.path.join(root, sub)
        if os.path.isdir(top):
            found.update(os.listdir(top))
    return found


def wanted_runpath(path, needed, names):
    here = os.path.dirname(path)
    entries = ["$ORIGIN"]
    for lib in needed:
        for folder in sorted(names.get(lib, ())):
            rel = os.path.relpath(folder, here)
            entry = "$ORIGIN" if rel == "." else "$ORIGIN/" + rel
            if entry not in entries:
                entries.append(entry)
    return entries


def expand(entry, path, stage):
    if entry.startswith("$ORIGIN"):
        return os.path.normpath(os.path.dirname(path) + entry[7:])
    return os.path.normpath(os.path.join(stage, entry.lstrip("/")))


def main(argv):
    if len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    stage = os.path.abspath(argv[1])
    root = os.path.expanduser("~/kanso-br/target")
    check = "--check" in argv
    if "--base" in argv:
        root = argv[argv.index("--base") + 1]
    patchelf = os.environ.get("PATCHELF",
                              os.path.expanduser("~/kanso-br/host/bin/patchelf"))
    names = library_names(stage)
    base = base_names(root)
    cc = os.environ.get("KANSO_CC", os.path.expanduser(
        "~/kanso-br/host/bin/x86_64-buildroot-linux-gnu-gcc"))
    toolchain = toolchain_compiler(cc) if check else None
    if check and toolchain is None:
        print("cannot run the Kanso toolchain %s" % cc, file=sys.stderr)
        return 2
    problems = 0
    changed = 0
    for top, _dirs, files in os.walk(stage):
        for name in files:
            path = os.path.join(top, name)
            if os.path.islink(path) or not is_elf(path):
                continue
            needed, runpath = dynamic(path)
            rel = os.path.relpath(path, stage)
            for lib in needed:
                if lib not in names and lib not in base:
                    print("missing  %s needs %s" % (rel, lib))
                    problems += 1
            if check:
                major = gcc_major(toolchain)
                for other in sorted(compilers(path)):
                    if gcc_major(other) != major:
                        print("compiler %s built by %s, not GCC %s"
                              % (rel, other, major))
                        problems += 1
                reach = set()
                for entry in runpath:
                    if not entry:
                        continue
                    target = expand(entry, path, stage)
                    if not target.startswith(stage) or not os.path.isdir(target):
                        print("escapes  %s RUNPATH %s" % (rel, entry))
                        problems += 1
                    else:
                        reach.add(target)
                from_base = []
                for lib in needed:
                    if lib in names and reach & names[lib]:
                        continue
                    if lib in base:
                        from_base.append(lib)
                    elif lib in names:
                        print("unreached %s needs %s" % (rel, lib))
                        problems += 1
                # A base library must define every version asked of it
                # (GLIBCXX_3.4.33 from a GCC 13 libstdc++ fails at load).
                if from_base:
                    needs = version_needs(path)
                    for lib in from_base:
                        lib_path = base_path(root, lib)
                        if lib_path is None:
                            continue
                        lacking = needs.get(lib, set()) - version_defs(lib_path)
                        if lacking:
                            print("version  %s needs %s from base %s"
                                  % (rel, " ".join(sorted(lacking)), lib))
                            problems += 1
                continue
            if not needed:
                continue
            want = wanted_runpath(path, needed, names)
            if want != runpath:
                subprocess.run([patchelf, "--set-rpath", ":".join(want), path],
                               check=True)
                changed += 1
    if not check:
        print("RUNPATH set on %d files" % changed)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
