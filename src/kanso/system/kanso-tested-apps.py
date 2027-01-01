#!/usr/bin/env python3
"""Check published apps against the next year's system and list those that fit.

usage: kanso-tested-apps.py --old LIBDIR --new LIBDIR --out FILE KPAC...

An app fits when every function and object it takes from a system library is
still there, at the same size for objects. That does not show that the app
works: a changed meaning needs a person to try it. The list goes into the
system package with "kanso-system-package.py --tested FILE".
NM names the nm to use, KPAC the kpac binary.
"""

import argparse
import concurrent.futures
import os
import subprocess
import sys
import tempfile

NM = os.environ.get("NM", "nm")
KPAC = os.environ.get("KPAC", "kpac")


def symbols(path, *options):
    done = subprocess.run([NM, "-DP", *options, path], capture_output=True,
        text=True)
    return [line.split() for line in done.stdout.splitlines()]


def exports(folder, names):
    found = {}
    for name in names:
        path = os.path.join(folder, name)
        if not os.path.exists(path):
            sys.exit("kanso-tested-apps: no %s in %s" % (name, folder))
        for fields in symbols(path, "--defined-only"):
            # name, kind, value, size. Only the size of an object matters.
            size = fields[3] if len(fields) > 3 and fields[1] in "VDBR" else ""
            found[fields[0].split("@")[0]] = size
    return found


def check(package, gone):
    info = subprocess.run([KPAC, "info", package], capture_output=True,
        text=True).stdout.splitlines()
    if not info:
        return package, "", "", ["cannot be read"]
    head = info[0].split("\t")
    with tempfile.TemporaryDirectory() as folder:
        if subprocess.run([KPAC, "extract", package, "--dest", folder],
                capture_output=True).returncode != 0:
            return package, head[2], head[3], ["cannot be unpacked"]
        wanted, own = set(), set()
        for top, _, files in os.walk(folder):
            for name in files:
                path = os.path.join(top, name)
                if os.path.islink(path):
                    continue
                with open(path, "rb") as f:
                    if f.read(4) != b"\x7fELF":
                        continue
                for fields in symbols(path):
                    plain = fields[0].split("@")[0]
                    (wanted if fields[1] in "Uwv" else own).add(plain)
                    # A copied object is defined in the app at the old size.
                    if fields[1] in "VDBR" and plain in gone:
                        wanted.add(plain)
    return package, head[2], head[3], sorted((wanted & gone)
        - (own - wanted))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--old", required=True)
    parser.add_argument("--new", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("packages", nargs="+")
    options = parser.parse_args()
    libraries = ("libbe.so", "libtracker.so", "libtranslation.so",
        "libmedia.so", "libbnetapi.so", "libdevice.so", "libkanso.so")
    libraries = [name for name in libraries
        if os.path.exists(os.path.join(options.old, name))]
    old = exports(options.old, libraries)
    new = exports(options.new, libraries)
    gone = {name for name, size in old.items() if new.get(name) != size}
    print("%d libraries, %d symbols, %d gone or resized"
        % (len(libraries), len(old), len(gone)))
    fit, not_fit = [], 0
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for package, name, version, missing in pool.map(
                lambda one: check(one, gone), options.packages):
            if missing:
                not_fit += 1
                print("needs a rebuild: %s %s: %s" % (name or package, version,
                    ", ".join(missing[:4])))
            else:
                fit.append("%s %s\n" % (name, version))
    with open(options.out, "w", encoding="utf-8") as out:
        out.writelines(sorted(fit))
    print("%d fit, %d do not" % (len(fit), not_fit))


if __name__ == "__main__":
    main()
