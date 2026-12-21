#!/usr/bin/env python3
# Pack the 2026.4 shared libraries as kind-lib packages.
#
# Each package contains only its own libraries, plug-ins and licenses,
# under usr/lib/kanso/lib/<package>/. RUNPATH is set here to that
# package's lib directory and the lib directories it links. Nothing
# is signed.

import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KPAC = os.environ.get(
    "KPAC", os.path.join(ROOT, "build/src/kanso/tools/kpac/kpac"))
PATCHELF = os.environ.get(
    "PATCHELF", os.path.expanduser("~/kanso-br/host/bin/patchelf"))
BASE = os.environ.get(
    "KANSO_BASE_PROVIDES",
    os.path.expanduser("~/kanso-br/images/base-provides-2026.4.txt"))
OUT = os.environ.get(
    "KANSO_LIB_OUT",
    os.path.expanduser("~/kanso-kpac-out/repack-2026.4/lib"))
QT = os.path.expanduser("~/kanso-qt/install")
SVG = os.path.expanduser("~/kanso-telegram/qt-extra")
PHASE1 = os.path.expanduser("~/kanso-kpac-out/deps-phase1")
LGPL = "/usr/share/common-licenses/LGPL-2.1"
KANSO_LICENSE = os.path.join(ROOT, "LICENSE")

# A lib entry is a SONAME resolved through ldconfig, or "kpac:LEAF:member"
# / "path:LEAF:absolute". plug is "relative/path:source".
def L(*sonames):
    return [("lib", s) for s in sonames]

def P(*pairs):
    return [("plug", rel, src) for rel, src in pairs]

def F(*pairs):
    return [("file", leaf, src) for leaf, src in pairs]


def telegram_kpac():
    found = sorted(glob.glob(os.path.join(PHASE1, "telegram-desktop-*-x86_64.kpac")))
    if len(found) != 1:
        sys.exit("kpac-pack-lib: expected one telegram-desktop kpac, found %s" % found)
    return found[0]


PACKAGES = [
    # Leaves first. dep names are other packages in this list.
    dict(name="icu74", version="74.2",
         summary="ICU 74 Unicode libraries",
         lic=["/usr/share/doc/libicu74/copyright"],
         deps=[],
         items=L("libicui18n.so.74", "libicuuc.so.74", "libicudata.so.74")),
    dict(name="pcre2-16", version="10.42",
         summary="PCRE2 16-bit library",
         lic=["/usr/share/doc/libpcre2-16-0/copyright"],
         deps=[],
         items=L("libpcre2-16.so.0")),
    dict(name="libmd-0", version="1.1.0",
         summary="Message digest library",
         lic=["/usr/share/doc/libmd0/copyright"],
         deps=[],
         items=L("libmd.so.0")),
    dict(name="libxau-6", version="1.0.9",
         summary="X11 authorisation library",
         lic=["/usr/share/doc/libxau6/copyright"],
         deps=[],
         items=L("libXau.so.6")),
    dict(name="libbsd-0", version="0.12.1",
         summary="BSD utility functions",
         lic=["/usr/share/doc/libbsd0/copyright"],
         deps=["libmd-0"],
         items=L("libbsd.so.0")),
    dict(name="libxdmcp-6", version="1.1.3",
         summary="X11 Display Manager Control Protocol",
         lic=["/usr/share/doc/libxdmcp6/copyright"],
         deps=["libbsd-0"],
         items=L("libXdmcp.so.6")),
    dict(name="libxcb-1", version="1.15",
         summary="X protocol C binding",
         lic=["/usr/share/doc/libxcb1/copyright"],
         deps=["libxau-6", "libxdmcp-6"],
         items=L("libxcb.so.1")),
    dict(name="libx11-6", version="1.8.7",
         summary="X11 client library",
         lic=["/usr/share/doc/libx11-6/copyright"],
         deps=["libxcb-1"],
         items=L("libX11.so.6")),
    dict(name="libxext-6", version="1.3.4",
         summary="X11 miscellaneous extensions",
         lic=["/usr/share/doc/libxext6/copyright"],
         deps=["libx11-6"],
         items=L("libXext.so.6")),
    dict(name="libglvnd", version="1.7.0",
         summary="OpenGL vendor neutral dispatch",
         lic=["/usr/share/doc/libglvnd0/copyright"],
         deps=["libx11-6"],
         items=L("libOpenGL.so.0", "libGLX.so.0", "libGLdispatch.so.0")),
    dict(name="graphite2", version="1.3.14",
         summary="Graphite2 font rendering",
         lic=["/usr/share/doc/libgraphite2-3/copyright"],
         deps=[],
         items=L("libgraphite2.so.3")),
    dict(name="harfbuzz", version="8.3.0",
         summary="HarfBuzz text shaping",
         lic=["/usr/share/doc/libharfbuzz0b/copyright"],
         deps=["graphite2"],
         items=L("libharfbuzz.so.0")),
    dict(name="brotli", version="1.1.0",
         summary="Brotli compression",
         lic=["/usr/share/doc/libbrotli1/copyright"],
         deps=[],
         items=L("libbrotlicommon.so.1", "libbrotlidec.so.1")),
    dict(name="libgpg-error", version="1.47",
         summary="GnuPG error codes",
         lic=["/usr/share/doc/libgpg-error0/copyright"],
         deps=[],
         items=L("libgpg-error.so.0")),
    dict(name="libgcrypt20", version="1.10.3",
         summary="Cryptographic library",
         lic=["/usr/share/doc/libgcrypt20/copyright"],
         deps=["libgpg-error"],
         items=L("libgcrypt.so.20")),
    dict(name="liblz4", version="1.9.4",
         summary="LZ4 compression",
         lic=["/usr/share/doc/liblz4-1/copyright"],
         deps=[],
         items=L("liblz4.so.1")),
    dict(name="liblzma", version="5.4.5",
         summary="XZ compression",
         lic=["/usr/share/doc/liblzma5/copyright"],
         deps=[],
         items=L("liblzma.so.5")),
    dict(name="libcap", version="2.66",
         summary="POSIX capability library",
         lic=["/usr/share/doc/libcap2/copyright"],
         deps=[],
         items=L("libcap.so.2")),
    dict(name="libsystemd", version="255.4",
         summary="systemd shared library",
         lic=["/usr/share/doc/libsystemd0/copyright"],
         deps=["libcap", "libgcrypt20", "liblz4", "liblzma"],
         items=L("libsystemd.so.0")),
    dict(name="dbus", version="1.14.10",
         summary="D-Bus message bus library",
         lic=["/usr/share/doc/libdbus-1-3/copyright"],
         deps=["libsystemd"],
         items=L("libdbus-1.so.3")),
    dict(name="libxkbcommon", version="1.6.0",
         summary="XKB keymap library",
         lic=["/usr/share/doc/libxkbcommon0/copyright"],
         deps=[],
         items=L("libxkbcommon.so.0")),
    dict(name="libgomp", version="16",
         summary="GCC OpenMP runtime",
         lic=["/usr/share/doc/libgomp1/copyright"],
         deps=[],
         items=L("libgomp.so.1")),
    dict(name="libb2", version="0.98.1",
         summary="BLAKE2 hash library",
         lic=["/usr/share/doc/libb2-1/copyright"],
         deps=["libgomp"],
         items=L("libb2.so.1")),
    dict(name="double-conversion", version="3.3.0",
         summary="Binary to decimal conversion",
         lic=["/usr/share/doc/libdouble-conversion3/copyright"],
         deps=[],
         items=L("libdouble-conversion.so.3")),
    dict(name="md4c", version="0.4.8",
         summary="Markdown parser",
         lic=["/usr/share/doc/libmd4c0/copyright"],
         deps=[],
         items=L("libmd4c.so.0")),
    dict(name="libsamplerate", version="0.2.2",
         summary="Sample rate conversion",
         lic=["/usr/share/doc/libsamplerate0/copyright"],
         deps=[],
         items=L("libsamplerate.so.0")),
    dict(name="opus", version="1.4",
         summary="Opus audio codec",
         lic=["/usr/share/doc/libopus0/copyright"],
         deps=[],
         items=L("libopus.so.0")),
    dict(name="openh264-7", version="2.4.1",
         summary="OpenH264 video codec",
         lic=["/usr/share/doc/libopenh264-7/copyright"],
         deps=[],
         items=L("libopenh264.so.7")),
    # Base already provides libwebp.so.7 and libsharpyuv.so.0.
    dict(name="libwebp", version="1.3.2",
         summary="WebP mux and demux",
         lic=["/usr/share/doc/libwebpdemux2/copyright",
              "/usr/share/doc/libwebpmux3/copyright"],
         deps=[],
         items=L("libwebpdemux.so.2", "libwebpmux.so.3")),
    dict(name="bglstub", version="1.0.0",
         summary="BGLView preload stub",
         lic=[KANSO_LICENSE],
         deps=[],
         items=F(("libbglstub.so",
                  "kpac:usr/lib/telegram/qt6/lib/libbglstub.so"))),
    # Same SONAMEs as the base image, which stops at GLIBCXX_3.4.30.
    # A newer copy is a different package so GCC 12 and GCC 14 can both
    # be installed. Apps that need the newer symbols require this package
    # by name. The base image is not upgraded.
    dict(name="gcc14-runtime", version="14.3.0",
         summary="GCC 14 C++ and libgcc runtime",
         lic=["/usr/share/doc/libstdc++6/copyright",
              "/usr/share/doc/libgcc-14-dev/copyright"],
         deps=[],
         items=F(
             ("libstdc++.so.6",
              "/usr/lib/x86_64-linux-gnu/libstdc++.so.6.0.35"),
             ("libgcc_s.so.1",
              "/usr/lib/x86_64-linux-gnu/libgcc_s.so.1"),
         )),
]


def qt_packages():
    base_libs = [
        "libQt6Core.so.6", "libQt6Gui.so.6", "libQt6Widgets.so.6",
        "libQt6Network.so.6", "libQt6DBus.so.6", "libQt6Concurrent.so.6",
        "libQt6PrintSupport.so.6", "libQt6Sql.so.6", "libQt6Xml.so.6",
        "libQt6OpenGL.so.6", "libQt6OpenGLWidgets.so.6",
    ]
    plugs = [
        ("platforms/libqhaiku.so", os.path.join(QT, "plugins/platforms/libqhaiku.so")),
        ("styles/libqhaikustyle.so", os.path.join(QT, "plugins/styles/libqhaikustyle.so")),
        ("imageformats/libqgif.so", os.path.join(QT, "plugins/imageformats/libqgif.so")),
        ("imageformats/libqico.so", os.path.join(QT, "plugins/imageformats/libqico.so")),
        ("imageformats/libqjpeg.so", os.path.join(QT, "plugins/imageformats/libqjpeg.so")),
        ("sqldrivers/libqsqlite.so", os.path.join(QT, "plugins/sqldrivers/libqsqlite.so")),
        ("tls/libqopensslbackend.so", os.path.join(QT, "plugins/tls/libqopensslbackend.so")),
        ("tls/libqcertonlybackend.so", os.path.join(QT, "plugins/tls/libqcertonlybackend.so")),
    ]
    items = [("file", leaf, os.path.join(QT, "lib", leaf)) for leaf in base_libs]
    items += P(*plugs)
    qt6_base_version = os.environ.get("KANSO_QT6_BASE_VERSION", "6.10.3")
    return [
        dict(name="qt6-base", version=qt6_base_version,
             summary="Qt 6 base libraries",
             licdir=os.path.join(os.path.expanduser("~/kanso-qt"),
                                 "qtbase-everywhere-src-6.10.3/LICENSES"),
             deps=["icu74", "pcre2-16", "libx11-6", "libglvnd", "harfbuzz",
                   "brotli", "dbus"],
             items=items),
        dict(name="qt6-svg", version="6.10.3",
             summary="Qt 6 SVG libraries",
             licdir=os.path.expanduser(
                 "~/kanso-telegram/src/qtsvg-everywhere-src-6.10.3/LICENSES"),
             deps=["qt6-base"],
             items=[
                 ("file", "libQt6Svg.so.6", os.path.join(SVG, "lib/libQt6Svg.so.6")),
                 ("file", "libQt6SvgWidgets.so.6",
                  os.path.join(SVG, "lib/libQt6SvgWidgets.so.6")),
             ] + P(
                 ("imageformats/libqsvg.so",
                  os.path.join(SVG, "plugins/imageformats/libqsvg.so")),
                 ("iconengines/libqsvgicon.so",
                  os.path.join(SVG, "plugins/iconengines/libqsvgicon.so")),
             )),
        dict(name="qt6-imageformats", version="6.10.3",
             summary="Qt 6 image format plug-ins",
             licdir=os.path.join(os.path.expanduser("~/kanso-qt"),
                                 "qtbase-everywhere-src-6.10.3/LICENSES"),
             deps=["qt6-base", "libwebp"],
             items=P((
                 "imageformats/libqwebp.so",
                 "kpac:usr/lib/telegram/plugins/imageformats/libqwebp.so",
             ))),
        dict(name="ffmpeg6", version="6.1.2",
             summary="FFmpeg 6 libraries",
             lic=[LGPL],
             deps=["opus", "openh264-7"],
             items=F(
                 ("libavcodec.so.60", "kpac:usr/lib/telegram/lib/libavcodec.so.60"),
                 ("libavformat.so.60", "kpac:usr/lib/telegram/lib/libavformat.so.60"),
                 ("libavutil.so.58", "kpac:usr/lib/telegram/lib/libavutil.so.58"),
                 ("libswscale.so.7", "kpac:usr/lib/telegram/lib/libswscale.so.7"),
                 ("libswresample.so.4", "kpac:usr/lib/telegram/lib/libswresample.so.4"),
                 ("libavfilter.so.9", "kpac:usr/lib/telegram/lib/libavfilter.so.9"),
             )),
    ]


def run(cmd):
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        sys.exit("kpac-pack-lib: command failed: %s" % " ".join(cmd[:6]))
    return proc


def ldconfig_map():
    out = subprocess.check_output(["ldconfig", "-p"], text=True)
    paths = {}
    for line in out.splitlines():
        if "=>" not in line or "x86-64" not in line:
            continue
        name, path = line.split("=>", 1)
        paths.setdefault(name.split()[0], path.strip())
    return paths


def load_base():
    names = set()
    with open(BASE) as fh:
        for line in fh:
            line = line.strip()
            if line.startswith("so:"):
                names.add(line[3:])
    return names


def is_elf(path):
    try:
        with open(path, "rb") as fh:
            return fh.read(4) == b"\x7fELF"
    except OSError:
        return False


def soname_of(path):
    proc = subprocess.run(["readelf", "-d", path], capture_output=True, text=True)
    if proc.returncode != 0:
        return None
    for line in proc.stdout.splitlines():
        if "Library soname:" not in line:
            continue
        i = line.find("[")
        j = line.find("]", i + 1)
        if i >= 0 and j > i:
            return line[i + 1:j]
    return None


def materialize(src, dest):
    if src.startswith("kpac:"):
        member = src[5:]
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        run([KPAC, "extract", "--member", member, "--output", dest, telegram_kpac()])
        return
    real = os.path.realpath(src)
    if not os.path.isfile(real):
        sys.exit("kpac-pack-lib: missing %s" % src)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    shutil.copyfile(real, dest)


def place_item(item, libdir, plugdir, ld):
    kind = item[0]
    if kind == "lib":
        soname = item[1]
        src = ld.get(soname)
        if not src:
            sys.exit("kpac-pack-lib: ldconfig has no %s" % soname)
        dest = os.path.join(libdir, soname)
        materialize(src, dest)
        return dest
    if kind == "file":
        leaf, src = item[1], item[2]
        dest = os.path.join(libdir, leaf)
        materialize(src, dest)
        return dest
    if kind == "plug":
        rel, src = item[1], item[2]
        dest = os.path.join(plugdir, rel)
        materialize(src, dest)
        return dest
    sys.exit("kpac-pack-lib: bad item %s" % (kind,))


def copy_licenses(pkg, stage_pkg):
    dest = os.path.join(stage_pkg, "licenses")
    os.makedirs(dest, exist_ok=True)
    n = 0
    for path in pkg.get("lic") or []:
        if not os.path.isfile(path):
            sys.exit("kpac-pack-lib: license missing %s" % path)
        name = os.path.basename(path)
        if name == "copyright":
            name = os.path.basename(os.path.dirname(path)) + "-copyright"
        shutil.copyfile(path, os.path.join(dest, name))
        os.chmod(os.path.join(dest, name), 0o644)
        n += 1
    licdir = pkg.get("licdir")
    if licdir:
        if not os.path.isdir(licdir):
            sys.exit("kpac-pack-lib: license dir missing %s" % licdir)
        target = os.path.join(dest, "LICENSES")
        shutil.copytree(licdir, target)
        for dirpath, dirnames, filenames in os.walk(target):
            os.chmod(dirpath, 0o755)
            for fn in filenames:
                os.chmod(os.path.join(dirpath, fn), 0o644)
        n += 1
    if n == 0:
        sys.exit("kpac-pack-lib: %s has no license" % pkg["name"])


def rpath_for(pkg):
    dirs = ["/usr/lib/kanso/lib/%s/lib" % pkg["name"]]
    for dep in pkg["deps"]:
        dirs.append("/usr/lib/kanso/lib/%s/lib" % dep)
    return ":".join(dirs)


def stage_package(pkg, work, ld):
    name = pkg["name"]
    root = os.path.join(work, name)
    if os.path.isdir(root):
        shutil.rmtree(root)
    libdir = os.path.join(root, "usr/lib/kanso/lib", name, "lib")
    plugdir = os.path.join(root, "usr/lib/kanso/lib", name, "plugins")
    os.makedirs(libdir, 0o755)
    copied = []
    for item in pkg["items"]:
        dest = place_item(item, libdir, plugdir, ld)
        if is_elf(dest):
            os.chmod(dest, 0o755)
            run([PATCHELF, "--set-rpath", rpath_for(pkg), dest])
        copied.append(dest)
    copy_licenses(pkg, os.path.join(root, "usr/lib/kanso/lib", name))
    for dirpath, dirnames, filenames in os.walk(root):
        os.chmod(dirpath, 0o755)
    return root, copied


def repo_provides(work, packages):
    lines = []
    for pkg in packages:
        root = os.path.join(work, pkg["name"])
        for dirpath, dirnames, filenames in os.walk(root):
            for fn in filenames:
                full = os.path.join(dirpath, fn)
                if not is_elf(full):
                    continue
                soname = soname_of(full)
                if soname:
                    lines.append("so:%s" % soname)
    path = os.path.join(work, "repo-provides.txt")
    with open(path, "w") as fh:
        fh.write("\n".join(sorted(set(lines))) + "\n")
    return path


def write_meta(pkg, stage, repo, meta_path):
    with open(meta_path, "w") as fh:
        fh.write("name %s\n" % pkg["name"])
        fh.write("version %s\n" % pkg["version"])
        fh.write("architecture x86_64\n")
        fh.write("summary %s\n" % pkg["summary"])
        fh.write("provides %s = %s\n" % (pkg["name"], pkg["version"]))
        fh.write("requires kanso_base >= 2026.4\n")
        fh.write("kind lib\n")
    run([
        os.path.join(ROOT, "scripts/kpac-deps.sh"),
        "--stage", stage,
        "--append", meta_path,
        "--base", BASE,
        "--readelf", "/usr/bin/readelf",
        "--repo-provides", repo,
    ])


def create_package(pkg, stage, meta_path):
    os.makedirs(OUT, exist_ok=True)
    # A version must not contain '-': the deps check takes the last
    # hyphen segment as the version.
    if "-" in pkg["version"]:
        sys.exit("kpac-pack-lib: version must not contain '-': %s" % pkg["version"])
    out = os.path.join(
        OUT, "%s-%s-x86_64.kpac" % (pkg["name"], pkg["version"]))
    if os.path.exists(out):
        os.remove(out)
    run([KPAC, "create", "--stage", stage, "--meta", meta_path, "--output", out])
    return out


def check_rpath(path, expect_prefix):
    proc = subprocess.run(["readelf", "-d", path], capture_output=True, text=True)
    if proc.returncode != 0:
        sys.exit("kpac-pack-lib: readelf failed on %s" % path)
    runpath = None
    for line in proc.stdout.splitlines():
        if "RUNPATH" not in line or "[" not in line:
            continue
        i = line.find("[")
        j = line.find("]", i + 1)
        runpath = line[i + 1:j]
    if not runpath or not runpath.startswith(expect_prefix):
        sys.exit("kpac-pack-lib: RUNPATH of %s is %s" % (path, runpath))


# These SONAMEs are also in the base image. gcc14-runtime ships a newer
# build of the same names. Every other overlap is still refused.
BASE_OVERLAP_OK = {"libstdc++.so.6", "libgcc_s.so.1"}


def runtime_ok(path):
    proc = subprocess.run(["readelf", "-V", path], capture_output=True, text=True)
    if proc.returncode != 0 or "GLIBCXX_3.4.32" not in proc.stdout:
        sys.exit("kpac-pack-lib: %s does not define GLIBCXX_3.4.32" % path)
    for major, minor in __import__("re").findall(r"GLIBC_(\d+)\.(\d+)", proc.stdout):
        if (int(major), int(minor)) > (2, 38):
            sys.exit("kpac-pack-lib: %s needs GLIBC_%s.%s" % (path, major, minor))


def main():
    for tool in (KPAC, PATCHELF, BASE, LGPL, KANSO_LICENSE):
        if not os.path.exists(tool):
            sys.exit("kpac-pack-lib: missing %s" % tool)
    ld = ldconfig_map()
    base = load_base()
    catalog = PACKAGES + qt_packages()
    names = [p["name"] for p in catalog]
    if len(names) != len(set(names)):
        sys.exit("kpac-pack-lib: duplicate package name")
    for pkg in catalog:
        for dep in pkg["deps"]:
            if dep not in names:
                sys.exit("kpac-pack-lib: %s depends on unknown %s" % (pkg["name"], dep))
    packages = catalog
    if len(sys.argv) > 1:
        wanted = sys.argv[1:]
        for name in wanted:
            if name not in names:
                sys.exit("kpac-pack-lib: unknown package %s" % name)
        packages = [p for p in catalog if p["name"] in wanted]
    work = os.path.join(OUT, ".stage")
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work, exist_ok=True)
    staged = []
    for pkg in packages:
        print("stage %s" % pkg["name"], flush=True)
        root, copied = stage_package(pkg, work, ld)
        check_rpath(copied[0], "/usr/lib/kanso/lib/%s/lib" % pkg["name"])
        staged.append((pkg, root))
    repo = repo_provides(work, packages)
    # A packaged SONAME that the base image already provides would make
    # two copies of one identity. Refuse that.
    with open(repo) as fh:
        for line in fh:
            name = line.strip()[3:]
            if name in base and name not in BASE_OVERLAP_OK:
                sys.exit("kpac-pack-lib: %s is already in the base image" % name)
    if len(sys.argv) > 1:
        # Requires are resolved against library packages already in OUT.
        extra = []
        for filename in sorted(os.listdir(OUT)):
            if not filename.endswith(".kpac"):
                continue
            proc = subprocess.run(
                [KPAC, "info", os.path.join(OUT, filename)],
                capture_output=True, text=True)
            if proc.returncode != 0:
                sys.exit("kpac-pack-lib: info failed for %s" % filename)
            for line in proc.stdout.splitlines():
                if line.startswith("provides\tso:"):
                    extra.append(line.split("\t", 2)[1])
        if extra:
            with open(repo, "a") as fh:
                for item in sorted(set(extra)):
                    fh.write(item + "\n")
    built = []
    for pkg, root in staged:
        meta = os.path.join(work, pkg["name"] + ".meta")
        write_meta(pkg, root, repo, meta)
        out = create_package(pkg, root, meta)
        if pkg["name"] == "gcc14-runtime":
            runtime_ok(os.path.join(
                root, "usr/lib/kanso/lib/gcc14-runtime/lib/libstdc++.so.6"))
        built.append(out)
        print("packed %s" % out, flush=True)
    check = os.path.join(ROOT, "scripts/kpac-deps-check.sh")
    env = os.environ.copy()
    env["KPAC"] = KPAC
    proc = subprocess.run([check, BASE, OUT], env=env)
    if proc.returncode != 0:
        sys.exit("kpac-pack-lib: deps check failed")
    shutil.rmtree(work)
    print("kpac-pack-lib: %d packages, check passed" % len(built))


if __name__ == "__main__":
    main()
