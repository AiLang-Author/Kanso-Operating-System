# Qt 6 shared runtime

Unsigned library packages, 2026-12-26. Nothing was signed or published.
`kpac-publish.sh` and `kpac-sign.sh` were not run. `~/kanso-keys` was
not opened. LibreOffice, FreeCAD, and qBittorrent recipes, launchers,
and packages were not edited. Telegram was not repacked.

The Qt libraries are the existing SSE2 prefix at `~/kanso-qt/install`
(qmake reports 6.10.3). That tree was not wiped and qtbase was not
rebuilt. `libqhaiku.so` and `libqhaikustyle.so` were rebuilt from a
`git archive` of HEAD of `/home/bob/kanso-wt/app-store` (branch
`reorg`, toplevel of that path) and installed over the two plug-in
files in that prefix. The working tree there was clean. Commits
`0430cc23e` (fonts via `find_directory`, warn instead of `qFatal`) and
`ef6a5558b` (OpenGL reported absent) are ancestors of that HEAD.
`5886be27b` later reverted `ef6a5558b`, and that revert is in HEAD, so
the plug-in that was packed does **not** force the raster backend for
every app. See "Left open".

Compiler for the plug-in and for `libbglstub.so`:
`$HOME/kanso-br/host/bin/x86_64-buildroot-linux-gnu-g++` (GCC 13.2.0).
The reused Qt libraries were already built with Ubuntu GCC 13.3. The
WebP plug-in was not rebuilt; see below. Host copies of the non-Qt
libraries were packed as the catalog already describes them. Highest
GLIBC version required by the packed ELFs that were checked is 2.38.

## Packages

All under `/home/bob/kanso-kpac-out/r4/`. No new output folder. Versions
have no `-`. Built with `App-Store-Scripts-Tools-Packager/kpac-pack-lib.py`. The four Qt
packages need libraries the base image does not provide (ICU 74, PCRE2
16-bit, libglvnd, HarfBuzz, Graphite, Brotli, D-Bus and what D-Bus
links, WebP mux/demux). Those were packed in the same run so
`kpac-deps-check.sh` can resolve them. `libx11-6` was not packed:
`base-provides-2026.4.txt` already provides `so:libX11.so.6`, and the
packer refuses a second copy. `libEGL.so.1`, `libfreetype.so.6`, and
`libfontconfig.so.1` are in the base image as well.

`qt6-base` still has a RUNPATH entry
`/usr/lib/kanso/lib/libx11-6/lib` because `packages.json` lists
`libx11-6` as a dependency. The directory is not in this set. The
loader skips a missing directory and uses the base `libX11.so.6`.

| File | Bytes | Provides | Requires |
| --- | ---: | --- | --- |
| `qt6-base-6.10.3-x86_64.kpac` | 14661204 | `qt6-base = 6.10.3`; `so:libQt6Concurrent.so.6`, `Core`, `DBus`, `Gui`, `Network`, `OpenGL`, `OpenGLWidgets`, `PrintSupport`, `Sql`, `Widgets`, `Xml` (each `= 0`) | `kanso_base >= 2026.4`; `so:libGLX.so.0`, `so:libOpenGL.so.0`, `so:libbrotlidec.so.1`, `so:libdbus-1.so.3`, `so:libharfbuzz.so.0`, `so:libicui18n.so.74`, `so:libicuuc.so.74`, `so:libpcre2-16.so.0` (each `>= 0`) |
| `qt6-svg-6.10.3-x86_64.kpac` | 381464 | `qt6-svg = 6.10.3`; `so:libQt6Svg.so.6`, `so:libQt6SvgWidgets.so.6` | `kanso_base >= 2026.4`; `qt6-base >= 6.10`; `so:libQt6Core.so.6`, `so:libQt6Gui.so.6`, `so:libQt6Widgets.so.6` |
| `qt6-imageformats-6.10.3-x86_64.kpac` | 121586 | `qt6-imageformats = 6.10.3` (the WebP plug-in has no SONAME) | `kanso_base >= 2026.4`; `qt6-base >= 6.10`; `so:libQt6Core.so.6`, `so:libQt6Gui.so.6`, `so:libwebpdemux.so.2`, `so:libwebpmux.so.3` |
| `bglstub-1.0.0-x86_64.kpac` | 2950 | `bglstub = 1.0.0` (no SONAME) | `kanso_base >= 2026.4` |
| `icu74-74.2-x86_64.kpac` | 13595595 | `icu74 = 74.2`; `so:libicudata.so.74`, `so:libicui18n.so.74`, `so:libicuuc.so.74` | `kanso_base >= 2026.4` |
| `pcre2-16-10.42-x86_64.kpac` | 239283 | `pcre2-16 = 10.42`; `so:libpcre2-16.so.0` | `kanso_base >= 2026.4` |
| `libglvnd-1.7.0-x86_64.kpac` | 145652 | `libglvnd = 1.7.0`; `so:libGLX.so.0`, `so:libGLdispatch.so.0`, `so:libOpenGL.so.0` | `kanso_base >= 2026.4` |
| `harfbuzz-8.3.0-x86_64.kpac` | 544507 | `harfbuzz = 8.3.0`; `so:libharfbuzz.so.0` | `kanso_base >= 2026.4`; `so:libgraphite2.so.3 >= 0` |
| `graphite2-1.3.14-x86_64.kpac` | 79241 | `graphite2 = 1.3.14`; `so:libgraphite2.so.3` | `kanso_base >= 2026.4` |
| `brotli-1.1.0-x86_64.kpac` | 95021 | `brotli = 1.1.0`; `so:libbrotlicommon.so.1`, `so:libbrotlidec.so.1` | `kanso_base >= 2026.4` |
| `dbus-1.14.10-x86_64.kpac` | 157468 | `dbus = 1.14.10`; `so:libdbus-1.so.3` | `kanso_base >= 2026.4`; `so:libsystemd.so.0 >= 0` |
| `libsystemd-255.4-x86_64.kpac` | 407193 | `libsystemd = 255.4`; `so:libsystemd.so.0` | `kanso_base >= 2026.4`; `so:libcap.so.2`, `so:libgcrypt.so.20`, `so:liblz4.so.1`, `so:liblzma.so.5` |
| `libcap-2.66-x86_64.kpac` | 23720 | `libcap = 2.66`; `so:libcap.so.2` | `kanso_base >= 2026.4` |
| `libgcrypt20-1.10.3-x86_64.kpac` | 581088 | `libgcrypt20 = 1.10.3`; `so:libgcrypt.so.20` | `kanso_base >= 2026.4`; `so:libgpg-error.so.0 >= 0` |
| `libgpg-error-1.47-x86_64.kpac` | 73997 | `libgpg-error = 1.47`; `so:libgpg-error.so.0` | `kanso_base >= 2026.4` |
| `liblz4-1.9.4-x86_64.kpac` | 68240 | `liblz4 = 1.9.4`; `so:liblz4.so.1` | `kanso_base >= 2026.4` |
| `liblzma-5.4.5-x86_64.kpac` | 111078 | `liblzma = 5.4.5`; `so:liblzma.so.5` | `kanso_base >= 2026.4` |
| `libwebp-1.3.2-x86_64.kpac` | 41407 | `libwebp = 1.3.2`; `so:libwebpdemux.so.2`, `so:libwebpmux.so.3` | `kanso_base >= 2026.4` |

sha256 of the four Qt packages:

```
a21b9c7ffb4acc67b04f04f976c19faeb59e7a763bbe51c9bec0b9764a30c173  qt6-base-6.10.3-x86_64.kpac
3c0e2b49b4aa200955cd53cf6faee6b0a6388876b7c4d8d7ff6d30103e913a85  qt6-svg-6.10.3-x86_64.kpac
9e68ae6bcb6d15019413515056833ff43b058c40bef62c0a790e0bc459e5948c  qt6-imageformats-6.10.3-x86_64.kpac
84ab604b8395044ff37132c641d6ed8b0e808cf10b3a6ad0e1a9a8e8f7f4c6a1  bglstub-1.0.0-x86_64.kpac
```

`qt6-base` ships Core, Gui, Widgets, Network, DBus, Concurrent,
PrintSupport, Sql, Xml, OpenGL, and OpenGLWidgets, plus plug-ins
`platforms/libqhaiku.so`, `styles/libqhaikustyle.so`, gif, ico, jpeg,
`sqldrivers/libqsqlite.so`, and the two tls backends. Wayland, EGLFS,
VNC, linuxfb, and Qt Test are not in the package. SONAME symlinks are
members (`libQt6Core.so.6 -> libQt6Core.so.6.10.3` and the same for the
other ten). `qt6-svg` ships Svg, SvgWidgets, `imageformats/libqsvg.so`,
and `iconengines/libqsvgicon.so`, with the two SONAME symlinks.

### Plug-in

`usr/lib/kanso/lib/qt6-base/plugins/platforms/libqhaiku.so` (814168
bytes) was built against this prefix.

- Build ID of packed `libQt6Core.so.6.10.3` and of
  `~/kanso-qt/install/lib/libQt6Core.so.6.10.3`:
  `f6b2f206d2ea501a931eda6f5a11193e4d371321`.
- Build ID of packed `libQt6Gui.so.6.10.3` and of the install copy:
  `15556b2dab553a5f2e1c7d6c378f44d84449b240`.
- The packed Core file is not byte-identical to the install file.
  `patchelf` rewrote RUNPATH. The build ID matches.
- `.comment` is `GCC: (Buildroot 2024.02) 13.2.0`.
- NEEDED includes `libbe.so`, `libtracker.so`, `libkanso.so`,
  `libOpenGL.so.0`, and also `libGLX.so.0`, `libfreetype.so.6`,
  `libfontconfig.so.1`, `libQt6Core.so.6`, `libQt6Gui.so.6`,
  `libQt6Widgets.so.6`.
- GLIBC versions: 2.2.5, 2.4, 2.14, 2.38. None newer.
- RUNPATH is only
  `/usr/lib/kanso/lib/qt6-base/lib` and the lib directories of icu74,
  pcre2-16, libx11-6, libglvnd, harfbuzz, brotli, and dbus. No `/home`,
  `/data`, `/tmp`, or sandbox path.
- The font string in the plug-in is
  `QFontDatabase: Cannot find the system font directory %s`. There is
  no `/system/data/fonts` string.
- `objdump -T libqhaiku.so | grep -c Qt_6_PRIVATE_API` is 288. The
  platform plug-in uses Qt private headers, so it is tied to this
  build. It ships inside `qt6-base`, not as an app.

`libbglstub.so` defines the four `BGLView` symbols the plug-in
references (constructor returns `this`, lock and unlock return, 
`GetGLProcAddress` returns null). It was compiled with the same GCC
13.2, has no NEEDED and no SONAME, and its RUNPATH is
`/usr/lib/kanso/lib/bglstub/lib`.

`libqwebp.so` in `qt6-imageformats` is the file from Telegram 7.1.3.1
(`usr/lib/kanso/telegram/plugins/imageformats/libqwebp.so`). Its
`.comment` is GCC 12.3.0 (Buildroot and "Kanso GCC 12.3.0"). It was
not rebuilt. GLIBC stays at 2.2.5 and 2.4.

## Private API, per app

`objdump -T | grep -c Qt_6_PRIVATE_API`. Nothing was removed from these
packages. They were not repacked.

| App | Where | Count | Shared or private |
| --- | --- | ---: | --- |
| telegram-desktop 7.1.3.1 | `usr/lib/kanso/telegram/Telegram` in `~/kanso-kpac-out/fixes/telegram-desktop-7.1.3.1-x86_64.kpac` | 80 | Private Qt. Stays self-contained, as the brief says. The `/usr/bin/Telegram` launcher is 0. |
| libreoffice 24.8.7.2.1 | `libvclplug_qt6lo.so`, `soffice.bin`, and `/usr/bin/LibreOffice` in `~/kanso-kpac-out/fixes/libreoffice-24.8.7.2.1-x86_64.kpac` | 0 | May require `qt6-base >= 6.10`. The archive still carries its own Qt under `usr/lib/kanso/libreoffice/qt6`. Not touched. |
| FreeCAD | no `.kpac` and no `FreeCAD` binary on this machine | not measured | Left open. |
| qBittorrent | no package and no binary on this machine | not measured | Left open. |

## Check

Rules 1 to 3 are `App-Store-Scripts-Tools-Packager/kpac-layout-check.py`, already called at the
end of `App-Store-Scripts-Tools-Packager/kpac-needed-check.sh`. The script was not edited. It
was not changed to skip any package.

On the 18 packages above (`kpac-needed-check.sh` with
`base-provides-2026.4.txt`), exit 0:

```
packages 18
elfs 43
unresolved: none
symbol versions: none
layout ok: bglstub 1.0.0
layout ok: brotli 1.1.0
layout ok: dbus 1.14.10
layout ok: graphite2 1.3.14
layout ok: harfbuzz 8.3.0
layout ok: icu74 74.2
layout ok: libcap 2.66
layout ok: libgcrypt20 1.10.3
layout ok: libglvnd 1.7.0
layout ok: libgpg-error 1.47
layout ok: liblz4 1.9.4
layout ok: liblzma 5.4.5
layout ok: libsystemd 255.4
layout ok: libwebp 1.3.2
layout ok: pcre2-16 10.42
layout ok: qt6-base 6.10.3
layout ok: qt6-imageformats 6.10.3
layout ok: qt6-svg 6.10.3
```

On Telegram 7.1.3.1
(`~/kanso-kpac-out/fixes/telegram-desktop-7.1.3.1-x86_64.kpac`), exit 0:

```
packages 1
elfs 62
unresolved: none
symbol versions: none
layout ok: telegram-desktop 7.1.3.1
```

Those two checks were run again against the copies in `r4` (the set
from a directory that holds only those 18 archives, and 7.1.3.1
alone). Both exited 0. The output above is that second run.

Telegram 7.1.3 was not checked.
`~/kanso-kpac-out/telegram-desktop-7.1.3-x86_64.kpac` is not on this
machine. A name search under `kanso-kpac-out`, `kanso-wt`,
`Kanso-App-Store`, `kanso-telegram`, `/tmp`, and the guest found no
`telegram-desktop-7.1.3-x86_64.kpac`. The 2026.4 catalog lists only
7.1.3.1. A browser user-agent gets HTTP 403 (the sign-in page) for
`https://kansoos.com/depot/files/2026.4/x86_64/telegram-desktop-7.1.3-x86_64.kpac`.
The same URL with `User-Agent: kpac/1` gets HTTP 404. The same 404
comes back for the test channel and for `7.1.3-1`. The test channel's
current package is `telegram-desktop-7.1.3-2`, which is a different
archive. The checker was not changed to invent a failure.

## Guest

Port 2225 was up at the end of this task (monitor
`/tmp/kanso-r4test-2225.sock`, `app_server`, Tracker, and Deskbar
running). QEMU was not started. Port 2224 was not used. HalBot on 2223
was not used.

`kpac install` of unsigned `bglstub` on the guest printed "Installing
bglstub. Total 3 KB." and then "the name or password is not valid".
The helper asks for a login, and this session is not interactive. The
file was removed from the guest `/tmp`. Nothing was activated.
`/usr/lib/kanso/lib` was empty. No sweep was run. LibreOffice was not
started. There is no screenshot.

## Left open

- Telegram 7.1.3 is not on disk and the depot file is HTTP 404 with
  a `kpac/1` user-agent, so the required fail of rules 1 and 3 was
  not shown on that archive. 7.1.3.1 passes. The checker was not
  weakened.
- `ef6a5558b` is not the code in HEAD. `5886be27b` restored
  `isOpenGLEnabled()` so only Telegram and Kotatogram are denied a GL
  context. Other Qt apps still get a `QHaikuGLContext`. FreeCAD's 3D
  view was the reason recorded on that revert. The packed plug-in
  follows HEAD, not the reverted commit.
- `libqwebp.so` is still the GCC 12.3 binary from Telegram 7.1.3.1.
- FreeCAD and qBittorrent were not measured and were not swept.
- LibreOffice 24.8.7.2.1 can use the shared runtime (private API count
  0) but still ships a private Qt. Its launcher was not changed.
- The guest did not install the unsigned packages, so there is no
  Start-menu result.
- `libx11-6` 1.8.7, `libxcb-1` 1.15, `libxau-6` 1.0.9 and `libxdmcp-6`
  1.1.3 are in `~/kanso-kpac-out/r4/`, with `libbsd-0` 0.12.1 and
  `libmd-0` 1.1.0 because `libXdmcp` needs them. The R4 image does not
  provide `libX11.so.6` to the loader, so that name was removed from
  `base-provides-2026.4.txt`. Repacked `qt6-base` and `libglvnd` now
  require `so:libX11.so.6`. All six are unsigned.
