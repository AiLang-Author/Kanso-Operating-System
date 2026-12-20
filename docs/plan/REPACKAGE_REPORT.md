# Repackage report

Parts 3 and 4. The packages are unsigned, under
`/home/bob/kanso-kpac-out/repack-2026.4/`. Nothing was signed, published,
or installed on the dev VM. Part 5 is not done.

`scripts/kpac-pack-lib.py` built 34 library packages.
`scripts/kpac-deps-check.sh` on that directory and
`base-provides-2026.4.txt` exited 0: no unprovided require, and no `so:`
name provided by two library packages.

## What was packed

Qt 6.10.3 comes from the existing SSE2 prefix and the qtsvg build, the
same version as the Kanso-Ports recipes. The other libraries are the host
copies already loaded by the guest, each with GLIBC at most 2.38. RUNPATH
is set at pack time to `/usr/lib/kanso/lib/<package>/lib` plus the lib
directories that package links. No `ld.so.conf` and no `LD_LIBRARY_PATH`.

| Package | Version | What it ships |
| --- | --- | --- |
| qt6-base | 6.10.3 | Core, Gui, Widgets, Network, DBus, Concurrent, PrintSupport, Sql, Xml, OpenGL, OpenGLWidgets. Plug-ins: haiku platform, haiku style, gif, ico, jpeg, qsqlite, the two tls backends. |
| qt6-svg | 6.10.3 | Qt Svg, Qt Svg Widgets, the svg image plug-in, the svg icon engine. |
| qt6-imageformats | 6.10.3 | The WebP image plug-in Telegram ships. |
| ffmpeg6 | 6.1.2 | avcodec 60, avformat 60, avutil 58, swscale 7, swresample 4, and avfilter 9. |
| icu74 | 74.2 | icudata, icui18n, icuuc. The base image has ICU 73. |
| pcre2-16 | 10.42 | The 16-bit PCRE2 library. Base has the 8-bit one. |
| libx11-6, libxext-6, libxcb-1, libxau-6, libxdmcp-6, libbsd-0, libmd-0 | | The X11 stack more than one app shares. |
| libglvnd | 1.7.0 | OpenGL, GLX, GLdispatch. |
| harfbuzz, graphite2 | 8.3.0, 1.3.14 | Text shaping and its Graphite dependency. |
| brotli | 1.1.0 | Common and decoder. |
| dbus, libsystemd, libcap, libgcrypt20, libgpg-error, liblz4, liblzma | | D-Bus and the libraries it links. |
| libxkbcommon, libgomp, libb2, double-conversion, md4c | | Shared by LibreOffice and Telegram. |
| libsamplerate, opus, openh264-7 | 0.2.2, 1.4, 2.4.1 | Shared audio and the OpenH264 FFmpeg links. |
| libwebp | 1.3.2 | WebP mux and demux. Base already provides `libwebp.so.7` and `libsharpyuv.so.0`. |
| bglstub | 1.0.0 | The BGLView preload stub both Qt apps ship. It has no SONAME. |

OpenGL and OpenGLWidgets are in qt6-base because the qt6_base recipe
provides them and Telegram links them. Wayland, EGLFS, VNC, linuxfb and
Qt Test are not in the package.

Plug-ins have no SONAME, so they are not `provides` lines. Part 4 still
has to drop the bundled copies of those filenames.

## Left unpacked

**qt6-declarative, qt6-multimedia, qt6-5compat.** No package in the 142
links `libQt6Qml`, `libQt6Multimedia`, or `libQt6Core5Compat`. The recipes
are the split to use when an app needs one. A source build of those
modules does not fit the free disk (about 8.7G, 97% full).

**ffmpeg7.** The ports tree has no ffmpeg 7 recipe. It has ffmpeg 6.1.6.
Telegram and Ardour both link FFmpeg 6.1.2 (`libavcodec.so.60` and the
matching avformat, avutil, swscale and swresample SONAMEs). Ardour's copy
is an mp3-only build of that same version (`--disable-everything`). The
shared package is Telegram's full 6.1.2 library, named `ffmpeg6`. There is
no `ffmpeg7` package.

**libxul.** Iceweasel is 153.5.1 and Mail Hound is 160.0. Those are
different Gecko versions, so `libxul.so` stays inside each app. The other
libraries that only those two ship stay bundled for the same reason:
`libonnxruntime.so`, `libgkcodecs.so`, `libmozavcodec.so`,
`libmozinference.so`, `libmozsqlite3.so`, `libfreeblpriv3.so`, `libnss3.so`,
`libmozavutil.so`, `libssl3.so`, `libsoftokn3.so`, `libmozsandbox.so`,
`libnspr4.so`, `libnssutil3.so`, `libsmime3.so`, `libfake.so`,
`libclearkey.so`, `liblgpllibs.so`, `libplc4.so`, `libfakeopenh264.so`,
`libplds4.so`, `libfreebl3.so`.

**Already in the base image.** `libstdc++.so.6`, `libgcc_s.so.1`,
`libz.so.1`, `libwebp.so.7`, `libsharpyuv.so.0`, and `libtranslation.so`
are not new packages. `libtranslation.so` is the Kanso translation kit.
Drumku and rktuner each bundle a larger unstripped copy of that same
SONAME. No library package provides it, so those copies stay. The base
copy stays too.

## Part 4

`kpac-solv-tests` orders `7.1.3-1` after `7.1.3` for an update of an
installed package and for a fresh install when both are available. The
seven repacked apps use that revision: the old version plus `-1`.

`scripts/kpac-repack-app.py` extracts the phase-1 package, drops every
bundled file whose name or DT_SONAME a library package provides, and
drops the Qt plug-ins and `libbglstub.so` by filename. Each remaining
ELF gets a RUNPATH. A private library that stays in the package is
`$ORIGIN`. A DT_NEEDED a library package provides is
`/usr/lib/kanso/lib/<package>/lib`. Shell scripts no longer export
`LD_LIBRARY_PATH`.

The other 135 phase-1 apps are unchanged, including rktuner.

| Package | Revision | What changed |
| --- | --- | --- |
| telegram-desktop | 7.1.3-1 | 58 bundled libraries and plug-ins removed (108M to 68M). Requires Qt 6 base and svg, ffmpeg6, opus, openh264, bglstub, and qt6-imageformats. Private copies kept: ada, fmt, minizip, openal, rnnoise, libudev, libwebp.so.7, libsharpyuv. |
| libreoffice | 24.8.7.2-1 | 44 bundled libraries and plug-ins removed (261M to 233M). Requires Qt 6 base, X11, brotli, ICU 74, and bglstub. `libswlo.so` and the other `libsw*lo.so` files stay. They are not libswscale. |
| ardour | 9.11.0-1 | 20 bundled libraries removed, and an unused libmp3lame. Requires X11, ffmpeg6, harfbuzz, opus, and libsamplerate. libavdevice and libpostproc stay in the package and take RUNPATH to ffmpeg6. |
| namp | 1.0.0-1 | 9 X11 and brotli libraries removed. |
| kasen | 1.0.1-1 | Bundled opus and libsamplerate removed. |
| drumku | 1.0.0-1 | Bundled libsamplerate removed. |
| namku | 1.0.0-1 | Bundled libsamplerate removed. |

Telegram and LibreOffice launchers are still small C programs. BusyBox
sh drops `LD_LIBRARY_PATH`. Each sets `QT_PLUGIN_PATH` to the library
packages and `LD_PRELOAD` to
`/usr/lib/kanso/lib/bglstub/lib/libbglstub.so`. The Haiku platform
plug-in references BGLView, and only that file defines it. It has no
SONAME, so the dependency tool does not see it. The same is true of the
WebP plug-in, which is why Telegram requires `qt6-imageformats` by
package name. Ardour's `usr/bin/Ardour` script, and its ffmpeg wrappers,
no longer export `LD_LIBRARY_PATH`. The ports sources for those
launchers match.

`kpac-deps-check.sh` on the flat set of 176 packages (135 unchanged
apps, these 7, and the 34 libraries) exited 0. Nothing required is
missing. No `so:` name is provided by more than one package. The files
still copied into more than one package are `libxul.so` and the other
Gecko-only libraries, plus `libstdc++.so.6`, `libgcc_s.so.1`,
`libz.so.1`, and `libtranslation.so`.

These packages have not been installed on the dev VM. Part 5 is the
signed test-channel run.
