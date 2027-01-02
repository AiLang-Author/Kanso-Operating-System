#!/usr/bin/env python3
"""Make the system package, kanso-system, or the one-time kanso-updater.

usage: kanso-system-package.py --version V --base ROOT --out DIR
           (--files DIR [--tested FILE] [--retire PACKAGE]...
            | --updater KPAC-ACTIVATE)
See README.md beside this file. NM and READELF name the tools to use.
KPAC_ORIGIN is the App Store repository's kpac-origin.py. The package is not
signed here: only the owner signs.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
# Modules that no other program links with.
NOT_LIBRARIES = ("usr/lib/python", "usr/lib/kanso/apps/", "usr/lib/kanso/add-ons/")
VERSION = re.compile(r"20\d\d\.[1-4](\.\d{1,3})?")


def fail(text):
    sys.exit("kanso-system-package: " + text)


def output(*command):
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode != 0:
        fail("%s: %s" % (command[0], done.stderr.strip()))
    return done.stdout


def library_facts(path):
    """(soname, exported symbols with their sizes for data) of a library."""
    dynamic = output(os.environ.get("READELF", "readelf"), "-dW", path)
    soname = re.search(r"SONAME.*\[(.*)\]", dynamic)
    symbols = set()
    for line in output(os.environ.get("NM", "nm"), "-DS", "--defined-only",
            path).splitlines():
        fields = line.split()
        name, kind = fields[-1], fields[-2]
        # A table of virtual functions or a data object that changes size
        # breaks the programs built with the old one.
        size = fields[1] if len(fields) == 4 and kind in "VDBRu" else ""
        symbols.add((name, size))
    return soname.group(1) if soname else "", symbols


def check_search_path(path, name):
    """A build leaves its own folders in a program. The image build takes them
    out. Here they would let an account that can write there replace a library."""
    dynamic = output(os.environ.get("READELF", "readelf"), "-dW", path)
    for paths in re.findall(r"\((?:RPATH|RUNPATH)\).*\[(.*)\]", dynamic):
        for one in paths.split(":"):
            if not re.match(r"(\$ORIGIN|/usr/lib)(/|$)", one):
                fail("%s looks for libraries in \"%s\"; use patchelf "
                    "--remove-rpath" % (name, one))


def check_library(new, old, name, same_year):
    new_name, new_symbols = library_facts(new)
    old_name, old_symbols = library_facts(old)
    if new_name != old_name:
        fail("%s: the soname changed from %s to %s" % (name, old_name, new_name))
    lost = sorted(s for s, _ in old_symbols - new_symbols
        if s.startswith("_ZTV") or s not in {n for n, _ in new_symbols})
    if lost:
        text = "%s: %d symbols gone or resized, such as %s" % (name, len(lost),
            ", ".join(lost[:5]))
        if same_year:
            fail("this breaks the ABI within a year: " + text)
        print("abi changed: " + text)
        return
    print("abi ok: %s, %d symbols" % (name, len(old_symbols)))


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as out:
        out.write(text)


def set_line(text, key, line):
    changed, count = re.subn(r"(?m)^%s.*$" % re.escape(key), line, text)
    if count != 1:
        fail("%r is in the base %d times" % (key, count))
    return changed


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    parser.add_argument("--base", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--tested", help="the list kanso-tested-apps.py wrote")
    parser.add_argument("--retire", action="append", default=[],
        help="an image program's package that the update removes")
    what = parser.add_mutually_exclusive_group(required=True)
    what.add_argument("--files")
    what.add_argument("--updater")
    options = parser.parse_args()
    if not VERSION.fullmatch(options.version):
        fail("%s is not year.quarter or year.quarter.fix" % options.version)
    release = ".".join(options.version.split(".")[:2])
    base, same_year = release, True

    with tempfile.TemporaryDirectory() as work:
        stage = os.path.join(work, "stage")
        if options.updater:
            name, summary = "kanso-updater", "Lets this Kanso install system updates"
            os.makedirs(stage + "/usr/bin")
            shutil.copy(options.updater, stage + "/usr/bin/kpac-activate")
        else:
            name, summary = "kanso-system", "Kanso OS " + options.version
            shutil.copytree(options.files, stage, symlinks=True)
            with open(options.base + "/usr/share/kanso/base-provides",
                    encoding="utf-8") as f:
                provides = f.read()
            with open(options.base + "/usr/lib/os-release",
                    encoding="utf-8") as f:
                os_release = f.read()
            found = re.search(r"(?m)^VERSION_ID=(20\d\d\.[1-4])$", os_release)
            if not found or found.group(1) > release:
                fail("the base is not Kanso %s or the release before it"
                    % release)
            base = found.group(1)
            # A new quarter starts from the release before it. A new year may
            # change the ABI, so it needs the list of apps that still run.
            if base != release and options.version != release:
                fail("fixes to %s need the files of %s as the base"
                    % (release, release))
            same_year = base[:4] == release[:4]
            if not same_year and not options.tested:
                fail("a new year needs --tested")
            write(stage + "/usr/share/kanso/base-provides", set_line(provides,
                "kanso_base = ", "kanso_base = " + options.version))
            if options.tested:
                shutil.copy(options.tested, stage + "/usr/share/kanso/tested-apps")
            commit = output("git", "-C", HERE, "rev-parse", "--short=12",
                "HEAD").strip()
            os_release = set_line(os_release, "VERSION=",
                'VERSION="%s"' % options.version)
            os_release = set_line(os_release, "VERSION_ID=",
                "VERSION_ID=" + release)
            os_release = set_line(os_release, "PRETTY_NAME=",
                'PRETTY_NAME="Kanso OS %s"' % options.version)
            write(stage + "/usr/lib/os-release",
                set_line(os_release, "BUILD_ID=", "BUILD_ID=" + commit))
        for folder, folders, files in os.walk(stage):
            os.chmod(folder, 0o755)
            for file in files:
                path = os.path.join(folder, file)
                if os.path.islink(path):
                    continue
                rel = os.path.relpath(path, stage)
                with open(path, "rb") as f:
                    elf = f.read(4) == b"\x7fELF"
                # The system starts some scripts only when they are executable,
                # and says nothing when one is not. Keep the base's mode.
                old = os.path.join(options.base, rel)
                mode = os.stat(old if os.path.isfile(old) else path).st_mode
                run = elf or rel.startswith("usr/bin/") or mode & 0o100
                os.chmod(path, 0o755 if run else 0o644)
                if elf:
                    check_search_path(path, rel)
                if elf and ".so" in file and os.path.exists(old) \
                        and not rel.startswith(NOT_LIBRARIES):
                    check_library(path, old, rel, same_year)
        meta = os.path.join(work, "meta")
        write(meta, "name %s\nversion %s\narchitecture x86_64\nsummary %s\n"
            "provides %s = %s\nrequires kanso_base >= %s\n%snet yes\n"
            % (name, options.version, summary, name, options.version, base,
                "".join("replaces %s >= 0\n" % one for one in options.retire)))
        origin = os.environ.get("KPAC_ORIGIN", os.path.expanduser(
            "~/Kanso-App-Store/App-Store-Scripts-Tools-Packager/kpac-origin.py"))
        output(sys.executable, "-I", origin, "write", "--folder", HERE,
            "--stage", stage, "--append", meta)
        with open(meta, encoding="utf-8") as f:
            # kpac-origin.py writes its values in hex.
            if "-dirty".encode().hex() in f.read():
                fail("commit the source first: a package made from changes "
                    "that are not committed cannot be signed")
        os.makedirs(options.out, exist_ok=True)
        package = os.path.join(options.out,
            "%s-%s-x86_64.kpac" % (name, options.version))
        output(os.environ.get("KPAC", "kpac"), "create", "--stage", stage,
            "--meta", meta, "--output", package)
        print(package)


if __name__ == "__main__":
    main()
