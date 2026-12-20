# Repackage report

Parts 3, 4, and the Part 5 size table. The packages are unsigned, under
`/home/bob/kanso-kpac-out/repack-2026.4/`. Nothing was signed, published,
or installed on the dev VM. The dev VM checks wait on signatures.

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

These packages have not been installed on the dev VM.

## Part 5

`kpac-deps-check.sh` on the flat set of 176 packages exited 0 again
after the final Telegram and LibreOffice requires were added. Nothing
required is missing. No `so:` name has two providers.

The download sizes below are the unsigned archives. A signature adds
95 bytes to each file.

| Download | Bytes | MiB |
| --- | ---: | ---: |
| Telegram 7.1.3, bundled | 112561583 | 107.3 |
| Telegram 7.1.3-1 plus the libraries it requires | 113717476 | 108.4 |
| LibreOffice 24.8.7.2, bundled | 273230500 | 260.6 |
| LibreOffice 24.8.7.2-1 after Telegram is installed | 243732802 | 232.4 |
| Telegram and LibreOffice, bundled | 385792083 | 367.9 |
| Telegram and LibreOffice, shared libraries once | 357450278 | 340.9 |
| Iceweasel 153.5.1 | 111552708 | 106.4 |
| Mail Hound 160.0 | 122230439 | 116.6 |
| All four, before | 619575230 | 590.9 |
| All four, after | 591233425 | 563.8 |

The four together are 28341805 bytes smaller, 27.0 MiB. Telegram on its
own is 1155893 bytes larger, because the shared Qt, ICU, and ffmpeg
packages are bigger than the copies that used to be trimmed into that
one archive. LibreOffice then adds its own archive plus `libxext-6`
(32000 bytes). Qt is not downloaded again. Iceweasel and Mail Hound
are unchanged. `libxul` stays inside each of them.

## Part 5 in the dev VM (2026-12-20)

The owner signed the 41 archives. All 41 verify against the release key.
They are on the `test` channel with their 2026.4 categories; the 34
libraries are in System Libraries. Nothing went to 2026.4. The dev VM was
built from origin/main plus the fixes below, with
`/etc/kanso/depot-channel` set to `test` and removed afterwards.

| Check | Result |
| --- | --- |
| 4. 7.1.3 to 7.1.3-1 update | Passes after fix 1. The plan adds six libraries and reuses the Qt LibreOffice brought: "Updating telegram-desktop 7.1.3 to 7.1.3-1 also installs: openh264-7, opus, qt6-svg, libwebp, ffmpeg6, qt6-imageformats. Total 82 MB." |
| 2. LibreOffice | Installs with 22 library packages in one transaction. |
| 1, 2. Telegram and LibreOffice run | **Fail.** Both launchers exit: "No such file or directory". Repack item A. |
| 3. Remove order | Passes. Removing Telegram keeps qt6-base for LibreOffice and removes qt6-svg, qt6-imageformats, libwebp. Removing LibreOffice removes qt6-base and 11 more. Removing the last five apps leaves `/usr/lib/kanso/lib` empty. |
| Five apps in one command | `kpac install ardour kasen drumku namku namp` passes after fix 2. |
| 9. Smoke | Kasen OK. Ardour, DRUMku, NAMku exit. Repack items B and C. |
| 5. Jailed app | Not run live. The jail starts only apps launched from the desktop session; a launch over SSH is refused, as designed. `kanso-jaild.cpp` binds `/usr/lib/kanso/lib` read-only into every jail. Run it with Telegram after item A. |
| 8. Account-owned files | None outside `/users`, `/data`, `/home`, `/tmp`. |
| 6, 7 | Above. |

### Fixed in kpac

1. `kpac update` said "Nothing to change" for Telegram. kpac passed the
   planner only installed packages whose exact version the catalog
   carries; with 7.1.3-1 alone on the channel, the installed 7.1.3 was
   left out. Every installed package now goes to the planner, by name and
   version when the catalog no longer has it. Test:
   `test_update_dropped_version`.
2. Two plug-in packages could not be installed together. Each declares
   `usr/lib/kanso/add-ons/media` and `.../VST3`, and activation refuses a
   directory another package owns. The same held for Iceweasel and Mail
   Hound (`usr/share/kanso/deskbar/menu/Applications`) and mtr and ncdu
   (`usr/share/man`). These are shared directories now.

### The catalog keeps one row per name

`depot_packages` holds one row per name and channel; the file scanned
last wins. With `telegram-desktop-7.1.3` and `7.1.3-1` both in `test`,
the catalog listed 7.1.3. Publish one file per package name to a
channel: when the revisions go to 2026.4, remove the old file first.

### Repack items for Grok

A. **Telegram and LibreOffice install no program.** Their payload is in
   `usr/lib/telegram/` and `usr/lib/libreoffice/`. Activation writes
   programs only under `/usr/bin`, `/usr/lib/kanso`, `/usr/share/kanso`,
   `/usr/lib/iceweasel` and `/usr/lib/mailhound`, and skips the rest
   without an error. The 2026.4 packages have the same layout, so a
   store install of either has never worked. Move them to
   `usr/lib/kanso/telegram/` and `usr/lib/kanso/libreoffice/`, like
   Ardour, and change the launchers in Kanso-Ports. Separately, activation
   should refuse a package with a file it will not place, not report OK.
B. **DRUMku and NAMku.** The repack set RUNPATH to
   `/usr/lib/kanso/lib/libsamplerate/lib` only. The bundled
   `libstdc++.so.6` in `/usr/lib/kanso/drumku` (`namku`) is no longer
   found: "GLIBCXX_3.4.32 not found". RUNPATH needs the private
   directory first, then the library package.
C. **Ardour.** The bundled cairo now gets libX11 from `libx11-6` but
   still loads the bundled libXrender: "libcairo.so.2: undefined symbol:
   XRenderCompositeText32". Unbundle the X11 family together, or keep it
   together.

After A, B and C: the owner signs the changed archives, Claude publishes
them to `test`, and checks 1, 2, 5 and 9 run again.

## Repack fixes

A to D are done. The new archives are unsigned in
`/home/bob/kanso-kpac-out/repack-2026.4/`. Nothing was signed or
published, and 2026.4 was not touched. No guest test was run.

### A. Telegram and LibreOffice

The payload is now under `/usr/lib/kanso/telegram/` and
`/usr/lib/kanso/libreoffice/`. Kanso-Ports launchers exec those paths
(`f0d1ced27`). The repack is `bbf0b57f`. Revisions are
`telegram-desktop 7.1.3-2` and `libreoffice 24.8.7.2-2`. The signed
`-1` files were left as they were. No member of either `-2` archive
still names `/usr/lib/telegram` or `/usr/lib/libreoffice`.

`/usr/lib/kanso/telegram/Telegram` RUNPATH is
`$ORIGIN/lib:/usr/lib/kanso/lib/ffmpeg6/lib:/usr/lib/kanso/lib/opus/lib:/usr/lib/kanso/lib/openh264-7/lib:/usr/lib/kanso/lib/qt6-base/lib:/usr/lib/kanso/lib/qt6-svg/lib`.
The `/usr/bin/Telegram` launcher has no RUNPATH; it only needs libc.

`soffice.bin` RUNPATH is `$ORIGIN`. `libvclplug_qt6lo.so` is
`$ORIGIN/../extra:/usr/lib/kanso/lib/qt6-base/lib:$ORIGIN`. The
`/usr/bin/LibreOffice` launcher has no RUNPATH.

### B. Own libraries first

`23eae47d`. When the repack rewrites RUNPATH it keeps every entry that
points inside the package, then appends library-package directories.
RKTuner already searched its own directory and was not rebuilt.

| Package | What loads first |
| --- | --- |
| DRUMku 1.0.0-2 | `/usr/bin/DRUMku`: `/usr/lib/kanso/drumku:/usr/lib/kanso/lib/libsamplerate/lib`. VST3 `DRUMku.so`: `/usr/lib/kanso/drumku`. Bundled `libstdc++.so.6`: `$ORIGIN`. |
| NAMku 1.0.0-2 | Same shape, with `/usr/lib/kanso/namku`. |
| Kasen 1.0.1-2 | `/usr/bin/Kasen` stays `$ORIGIN/../lib/kanso/apps`. `Kasen.so`: `$ORIGIN/../kasen:/usr/lib/kanso/lib/libsamplerate/lib`. `libsndfile.so.1`: `$ORIGIN:/usr/lib/kanso/lib/opus/lib`. `libstdc++.so.6`: `$ORIGIN`. |
| NAMP 1.0.0-2 | VST3 stays `$ORIGIN/../../../../../../namp`. `libcairo.so.2`: `$ORIGIN` then libx11-6, libxext-6, and libxcb-1. Not rebuilt again for C. |
| RKTuner 1.0.0 | Unchanged phase-1 archive. |

### C. Ardour keeps its own X11 libraries

Choice: keep the family bundled inside Ardour. That is the Alpha1
option. New X.Org library packages were not built.

Ardour's `libX11.so.6` exports `XRenderCompositeText32` and needs
libbe and libkanso. The `libx11-6` package is X.Org libX11 1.8.7 and
does not export that symbol. The other bundled X libraries are SONAME
`.so.6`. The host copies are `.so.1`, `.so.2`, and `.so.3`. libxml2,
avdevice, and postproc stay inside the package. The library-package
count stays 34.

`9.11.0-2` (`9251365c`) puts phase-1 `libX11.so`, `libX11.so.6`,
`libXext.so`, and `libXext.so.6` back, and drops requires
`so:libX11.so.6` and `so:libXext.so.6`. A SONAME the package already
carries is not also searched in the library package, so cairo does
not fall through to `libx11-6`.

`libcairo.so.2.11802.2` RUNPATH is `$ORIGIN`. `libXrender.so.6` is
`$ORIGIN`. `libX11.so.6` is `$ORIGIN:$ORIGIN/ardour9`.
`ardour-9.11.0` is
`$ORIGIN:$ORIGIN/..:/usr/lib/kanso/lib/harfbuzz/lib:/usr/lib/kanso/lib/libsamplerate/lib`.
Requires are kanso_base plus libavcodec, libavfilter, libavformat,
libavutil, libharfbuzz, libopus, libsamplerate, libswresample, and
libswscale.

### D. A skipped file is not a successful install

An app file or symlink that `member_disk_ok()` refuses fails
activation with `KPAC_ERR_META` before any blob or package row is
written. The helper log line is `kpac-activate: refused <path>`.
Directories are unchanged. `cli` packages keep their own path.
`kanso-sdk` still uses `sdk_file_ok()`. The allowed folders were not
widened.

`kpac_activate_tests.cpp` covers an app package with
`usr/lib/elsewhere/prog`: activation returns `KPAC_ERR_META`, the log
names `/usr/lib/elsewhere/prog`, and no file, directory, blob, or
package row is left behind. An ordinary app that ships headers is
refused the same way. `kanso-sdk` still installs those files. The case
runs as `kpac-vfs-activate-tests` against a local Postgres.
`kpac-solv-tests`, `kpac-install-tests`, `kpac-transaction-tests`, and
`kpac-activate-tests` pass.

Scan of 190 archives under `deps-phase1/` and `repack-2026.4/` (one
real file each; `set/` links point at those files). The only failures
are the old Telegram and LibreOffice layouts:

| Archive | Result |
| --- | --- |
| `telegram-desktop-7.1.3` (phase 1) | fail, `usr/lib/telegram/` |
| `telegram-desktop-7.1.3-1` | fail, same layout |
| `telegram-desktop-7.1.3-2` | pass |
| `libreoffice-24.8.7.2` (phase 1) | fail, `usr/lib/libreoffice/` |
| `libreoffice-24.8.7.2-1` | fail, same layout |
| `libreoffice-24.8.7.2-2` | pass |

Nothing else failed.

### Host checks

`kpac-deps-check.sh` on 176 packages, with the `-2` file in place of
the `-1` for the seven revisions, exits 0. Nothing required is
missing. No SONAME is provided by two library packages.

`scripts/kpac-needed-check.sh` on that same set read 904 ELFs. Every
NEEDED in the seven revisions resolves through that object's RUNPATH
to the same archive, a library package it requires, or
`base-provides`. 125 other packages do not: the thin `/usr/bin/<App>`
launcher NEEDs `<App>.so` and the kpac has no RUNPATH. The system-image
copy of that launcher has RUNPATH `/usr/lib/kanso/apps` (StyledEdit and
Clock were compared). The module is in the package at
`usr/lib/kanso/apps/<App>.so`. Those archives were not part of A to D
and were not rebuilt.

### Archives to sign

Unsigned. The signed `-1` next to each one was not replaced.

| File | Bytes | sha256 |
| --- | --- | --- |
| `telegram-desktop-7.1.3-2-x86_64.kpac` | 70427047 | `9bcce64804c6abd858de85440cf8683f19fcc0b663c251f3353bc6ad24f335e4` |
| `libreoffice-24.8.7.2-2-x86_64.kpac` | 243725458 | `0a4feb653427fbb203958a8051d92cd814c63cfa9aa70a339f0e7b790451b6e5` |
| `drumku-1.0.0-2-x86_64.kpac` | 6277078 | `a32e20789b1c904d82f7ac5c083edff02a872fc55d2bb35e2a88405f8536b073` |
| `namku-1.0.0-2-x86_64.kpac` | 3621611 | `22fa97e8f993b300e663135123c44cb02e49b64403356744aa4e0080334f1ac4` |
| `kasen-1.0.1-2-x86_64.kpac` | 11007577 | `fac0b90057cf211de60910d6e34545436a8c9ac8983a9fdf628d57af6a7180e5` |
| `namp-1.0.0-2-x86_64.kpac` | 8965901 | `240b997ed056009fad6d65310787c895080220bbc98cafa97315715e64f9d769` |
| `ardour-9.11.0-2-x86_64.kpac` | 54037499 | `85d3fe7237375435e0cc47dc43ffd33dbbf9b850d16eef7109766aa8d5762fd3` |

All seven are in `/home/bob/kanso-kpac-out/repack-2026.4/`. After they
are signed, publish them to `test` only. Do not put these revisions on
2026.4. Then rerun Telegram and LibreOffice starting, the jailed app,
and the smoke tests.
