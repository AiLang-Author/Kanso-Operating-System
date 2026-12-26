# Brief: one shared Qt 6 runtime for store apps

For Grok. Owner signs and publishes; you build, check, test on the mule
and write the report.

## Why

Telegram 7.1.3 in the store did not start for anyone. Three faults:

1. Its RUNPATH pointed at the build machine
   (`/data/sandboxes/telegram/...`), so `libudev.so.1` was not found.
2. Its launcher already used the repack layout: `LD_PRELOAD` of
   `/usr/lib/kanso/lib/bglstub/lib/libbglstub.so` and a `QT_PLUGIN_PATH`
   into shared Qt packages. Those packages were never published, so the
   paths did not exist.
3. The Qt platform plug-in (`libqhaiku.so`) hard-coded
   `/system/data/fonts/ttfonts` and called `qFatal` when it was missing.
   Kanso has no `/system`. Every Qt app aborted at start.
   `QT_QPA_FONTDIR` does not help; qhaiku ignores it.

Telegram 7.1.3.1 (published by the owner) is self-contained: its own Qt
under `/usr/lib/kanso/telegram/qt6`, `$ORIGIN` RUNPATHs, the Qt symlinks,
and a plug-in built from `~/kanso-qt/ports` 0430cc23e, which finds the
fonts with `find_directory(B_SYSTEM_FONTS_DIRECTORY)` + `ttfonts` and
warns instead of aborting. Launcher: `src/kanso/tools/kpac/launchers/telegram.c`,
recipe `src/kanso/tools/kpac/recipes/telegram-desktop.meta` (5833f129).

That fixes one app. LibreOffice, FreeCAD, qbittorrent and the rest need
one shared Qt, not a copy each.

## Goal

Library packages `qt6-base`, `qt6-svg`, `qt6-imageformats` and `bglstub`
at Qt 6.10.3, as already designed in `docs/plan/REPACKAGE_REPORT.md` and
`docs/plan/PACKAGE_DEPENDENCIES_STUDY.md`. Apps require them with `>=`:

```
requires qt6-base >= 6.10
```

Qt 6 keeps the public ABI across minor releases, so a 6.10 app runs on a
later 6.x `qt6-base`. The `so:libQt6Core.so.6` provides stay as the
report has them.

The repack set from that report (`~/kanso-kpac-out/repack-2026.4/`) is
gone from disk. Rebuild it with `App-Store-Scripts-Tools-Packager/kpac-pack-lib.py`. Disk is near
full: check `df -h ~` first and delete your own scratch when done.

## Apps that use Qt private API

An app that links Qt private symbols breaks on any other Qt build, even
the same version with other flags. Check every Qt app:

```
objdump -T <binary-or-lib> | grep -c Qt_6_PRIVATE_API
```

- Zero: the app goes on the shared runtime with `>=`.
- Non-zero: the app keeps a private Qt (as Telegram 7.1.3.1 does), or
  requires `qt6-base = 6.10.3` exactly. Say which one in the report, per
  app. Telegram stays self-contained for now.

## The platform plug-in

- Build `libqhaiku.so` from committed `~/kanso-qt/ports` HEAD, which has
  0430cc23e (fonts) and ef6a5558b (OpenGL reported absent, raster
  backend). The working tree there has someone else's uncommitted edits
  (`src/kanso/qt6/CMakeLists.txt`, `build-qtbase.sh`,
  `platform/qhaikuintegration.cpp`, `platform/qhaikuwindow.cpp`,
  `platform/qhaikuwindow.h`). Do not build from the working tree and do
  not commit or revert those files. Export HEAD and build there:

  ```
  git -C ~/kanso-qt/ports archive HEAD src/kanso/qt6 | tar -x -C <scratch>
  ```

  Configure like `~/kanso-qt/build-plugin` (same `CMAKE_CXX_FLAGS`, the
  SSE2-only set; `CMAKE_PREFIX_PATH=~/kanso-qt/install`).
- The plug-in must be built against the same Qt as `qt6-base`. Compare
  the build IDs (`readelf -n`) of the Qt libraries you pack with
  `~/kanso-qt/install/lib`.
- GLIBC symbol versions at most 2.38 (`objdump -T | grep GLIBC_`).
- Its NEEDED list includes `libbe.so`, `libtracker.so`, `libkanso.so`
  (from the base system) and `libOpenGL.so.0`.

## Package rules (all Qt packages, and every app that uses them)

1. **No build-machine paths in RUNPATH.** Only `$ORIGIN/...` or
   `/usr/lib/kanso/lib/<package>/lib`. Nothing under `/home`, `/data`,
   `/tmp` or a sandbox.
2. **Symlinks are members.** `libQt6Core.so.6 -> libQt6Core.so.6.10.3`
   and the rest. Check with `kpac list <file> | grep symlink`. An
   extraction that skips symlinks leaves the app unable to load Qt.
3. **A launcher references only paths that the package, its requires, or
   the base system ship.** That covers `LD_PRELOAD`, `QT_PLUGIN_PATH` and
   the exec target.
4. **Add a check** that fails a package on rules 1-3: either extend
   `App-Store-Scripts-Tools-Packager/kpac-needed-check.sh` or add a sibling script it calls. Run
   it on the whole set and on the published Telegram 7.1.3
   (`~/kanso-kpac-out/telegram-desktop-7.1.3-x86_64.kpac`), which must
   fail rule 1 and rule 3. 7.1.3.1 must pass.
5. Versions cannot contain `-` (`kpac` rejects them).

## A trap in the Kanso tree

`src/kanso/libs/include/flat/dirent.h` is the Kanso `struct dirent`
layout. A program that does not link libkanso but has `libs/include/flat`
on its include path reads glibc's `readdir` records with the wrong
layout, so every name comes back garbled. That broke the audio policy
(fixed in 916520ec). Launchers and other small helpers take headers from
`libs/include` (`<kanso/shared/...>`), never `flat`.

## Testing

- The R3 mule: SSH on port 2224, QEMU monitor socket
  `/tmp/kanso-mule-2224.sock`, sign-in admin / password. One QEMU window
  at a time: `pgrep -af qemu-system` first. Do not stop Grok's or
  anyone else's VM.
- Copy test files in root-owned (`tar --owner=0 --group=0`).
- Start a GUI app as the signed-in user with the Deskbar environment:

  ```
  d=$(pidof Deskbar|cut -d" " -f1)
  su admin -s /bin/sh -c "env -u SHELL $(tr "\0" " " </proc/$d/environ) /usr/bin/<App>"
  ```

  The bar is a window on screen (monitor `screendump`), no crash box,
  readable text. Not `--headless`.
- Test at least: LibreOffice on the shared runtime, one more Qt app
  from the ports set, and Telegram 7.1.3.1 still starting beside them.
- Do not test on the PC (10.42.0.240) without asking the owner, and
  never reboot it.

## Do not

- Sign, publish, or run `App-Store-Scripts-Tools-Packager/kpac-publish.sh` on this set. Packages
  go to 2026.4 only after the owner reads the report.
- Touch the signing key, or put any API login or OAuth file in a package.
- Edit `src/haiku-upstream`, `src/linux-upstream`,
  `src/kanso/libs/libkanso/port/Port.h`, or `docs/plan/lanes/vfs/*`.

## Deliverable

`docs/plan/QT_RUNTIME_REPORT.md`:

- The packages built, sizes, provides and requires.
- Per Qt app: private API count, shared or private Qt, and what was
  removed from it.
- The check script's output on the set, on Telegram 7.1.3 and on 7.1.3.1.
- Mule screenshots of each tested app.
- Anything left open.

Commit as `Ailang-author` / `bob@pop-os.lan`, named files only, no
co-author trailer.
