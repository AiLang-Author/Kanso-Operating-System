# R4 release prep: rebuild, repackage and re-sign for GCC 13

Kanso V1 Beta R4 is the first release on the GCC 13 base. The image is
already built with buildroot GCC 13.2 (libstdc++.so.6.0.32,
GLIBCXX_3.4.32). Every store package is rebuilt with the same compiler,
checked, signed by the owner, and replaced in the 2026.4 channel. The
rules are in CLAUDE.md (one compiler) and GROK_ONE_TOOLCHAIN.md.

The store has 221 packages (kansoos.com catalog, 2026-12-25): System &
Utilities 126, Multimedia & Audio 21, Productivity & Office 20,
Graphics & Design 13, Internet & Networking 13, Development &
Engineering 11, Games 11, Command-line Tools 6. The published files
need an account to download, so they were not scanned. Every package is
rebuilt.

## Rules for every lane

- **One tree per repo, no branches.** Kanso OS is `~/kanso-wt/main` on
  `main`; the App Store is `~/Kanso-App-Store` on `master`. Don't create
  worktrees, clones or branches. Several sessions share each tree:
  commit named files only.

- **Compiler:** `~/kanso-br/host/bin/x86_64-buildroot-linux-gnu-gcc`/`g++`
  (GCC 13.2). No `/usr/bin/c++`, no GCC 12 or 14. The SDK also has clang 21,
  only for a project GCC cannot build (Chromium). The signing gate
  (`App-Store-Scripts-Tools-Packager/kpac-self-contained.py`) still refuses a clang-built file, so a
  clang package needs the owner's decision before it is signed.
- **Runtime libraries:** ship no libstdc++ or libgcc_s; the base has them.
  The base has no libgomp: it is the shared `libgomp` package in
  `System-Libraries/system/`, and an app that uses OpenMP requires it.
- **`~/kanso-br` is read-only for workers.** Only Claude runs buildroot,
  and not while a lane is compiling. Ask in the thread first.
- **The gate:** `python3 -I App-Store-Scripts-Tools-Packager/kpac-self-contained.py STAGE --check`
  exits 0 on every stage before it is packed. `kpac-sign.sh` runs the
  same check and refuses the whole batch if one package fails.
- **Version (owner, 2026-12-25: bump every package):** add or raise the last component, as LibreOffice
  24.8.7.2.1 and Telegram 7.1.3.1 did (`1.0.0` becomes `1.0.0.1`). The
  same version would not reach installed systems.
- **Proof:** each app launches in a guest running the R4 base and its
  window shows (`scripts/kanso-app-smoke.sh`). CLI packages run
  `--version`.
- **Output:** unsigned `.kpac` files go in `~/kanso-kpac-out/r4/`, one
  flat folder for every lane. Delete each stage once it is packed. No
  other new folders; the disk has 20 GB free.
- **Don't** sign, publish, run `kpac-publish.sh`, or touch `~/kanso-keys`.
  The owner signs and uploads after reading the lane report.
- Commit as Ailang-author, named files only (`git commit -- paths`). No
  force-push.

## Lane A (Grok): apps built from the Kanso tree

The packages built by `kanso_finish_ported_apps()` and the
`kanso_package` CMake components (about 130: Kanso apps, preferences,
demos, games, desk accessories). Same path as GROK_KPAC_REBUILD.md,
now with the GCC 13 cross build.

1. Pull origin main. Cross-build with the buildroot toolchain
   (`scripts/kanso-dev.sh` build into `build-guest/`).
2. Pack each `kpac-<name>` component with the raised version.
3. Check: `readelf -d` shows RUNPATH `/usr/lib/kanso/apps` on three
   random launchers; `readelf -p .comment` shows `GCC: (Buildroot
   2024.02...) 13.2.0` and nothing else.
4. Report: `docs/plan/R4_LANE_A_REPORT.md`, one line per package (name,
   version, `--check` exit, smoke result).

## Lane B (Grok): App Store ports and gcc14-runtime

The `App-Store-Scripts-Tools-Packager/kpac-port.sh <category>/<port>` packages: command-line
tools (7zip, btop, ...), Ardour, DRUMku, NAMku, Kasen and the other
ports. `kpac-port.sh` already sets `CC`/`CXX` to the SDK compiler.

1. Retire `gcc14-runtime` first: drop it from every `requires`, every
   RUNPATH (`/usr/lib/kanso/lib/gcc14-runtime`), `kpac-pack-lib.py` and
   `kpac-needed-check.sh`. DRUMku and NAMku lose their private libstdc++.
   The catalog entry for `gcc14-runtime` is removed at publish time (owner).
2. Rebuild each port. List any that fail on GCC 13.2 with the first
   error; don't patch around a compiler error by switching compiler.
3. Report: `docs/plan/R4_LANE_B_REPORT.md`, same columns as Lane A.

## Lane C (Grok): Qt 6 runtime, shared libraries, Qt and office apps

Order matters: the libraries first, then the apps that use them.

1. Rebuild qtbase 6.10.3 and the qhaiku platform/style plug-ins with the
   buildroot g++ (today built with `/usr/bin/c++`). The qhaiku source is
   `~/Kanso-App-Store/shared/qt6` on master; `~/kanso-qt/ports` is gone, so
   reconfigure `~/kanso-qt/build-plugin` against the new path. Then
   qtsvg and qtimageformats.
2. Re-pack the shared library set with `App-Store-Scripts-Tools-Packager/kpac-pack-lib.py`
   (REPACKAGE_REPORT.md table: qt6-base, qt6-svg, qt6-imageformats,
   ffmpeg6, icu74, pcre2-16, the X11 set, libglvnd, harfbuzz, ...).
   Those were copied from the host Ubuntu system; any that fails the
   compiler check is rebuilt from source with the SDK compiler. `libgomp`
   is packed from `System-Libraries/system/`. `App-Store-Scripts-Tools-Packager/kpac-deps-check.sh`
   exits 0 on the folder.
3. Then KMyMoney, FreeCAD and LibreOffice on the shared runtime, and
   Telegram 7.1.3.1 with its own Qt (recipe note:
   `src/kanso/tools/kpac/recipes/telegram-desktop.meta`).
4. LibreOffice segfaults in libkanso before its window on the shared
   runtime. Pack it, record the crash, and leave the fix to Claude.
5. Commit the uncommitted qt-runtime files, now uncommitted in
   `~/kanso-wt/main` (`App-Store-Scripts-Tools-Packager/kpac-layout-check.py`,
   `App-Store-Scripts-Tools-Packager/kpac-share-qt.py`, `App-Store-Scripts-Tools-Packager/launchers/kmymoney.c`, the
   `kpac-pack-lib.py` and `kpac-needed-check.sh` edits, the Telegram
   note), or say which to drop.
6. Report: `docs/plan/QT_RUNTIME_REPORT.md` (never written for the
   first round) with the library table and the app results.

## Lane D (PC bot): Iceweasel

Iceweasel 153.5.14 and Mail Hound 160.0 are signed and published, and the
R4 image takes both from the store (`scripts/kanso-image-kpacs.sh`).
Iceweasel 153.5.14 is Firefox 153.5.1 ESR (BuildID 20261224232850). Its
libxul.so was built with clang 21.1.8 and rustc 1.90, on GCC 12.3 start
files, so it does not pass the GCC 13 signing gate as written. A GCC 13
build, or the owner's exception for it, is still open. Mail Hound's libxul.so
is stripped, so the gate judges it by its symbol versions alone.
Widevine is locked: don't change the GMP/nsAppShell code, and run
`check_widevine_lock.sh` before handing over. Unsigned `.kpac` to the owner.

## Lane E (Claude)

- LibreOffice libkanso segfault (from Lane C).
- Rebuild `kanso-cli-claude` and `kanso-cli-grok` packages if they hold
  compiled code; no OAuth or API login in either.
- Freeze, then `scripts/kanso-release.sh` for the R4 image (no SSH key),
  the release gate, the 8-boot QEMU matrix and the smoke run
  (SHIP_RELEASE.md).
- Release notes with kansoos.com/hardware, known problems listed honestly.
- The SDK is part of R4 (owner, 2026-12-25). One SDK, GCC 13.2, built from
  `Development-Engineering/kanso-sdk` in the Kanso App Store with
  `scripts/kanso-buildroot-dev.sh`. It ships no libstdc++ or libgcc_s. It
  replaces the GCC 12.3 release, the host tools release and the PC's
  `/opt/kanso-gcc-13`.
- FreeCAD's package must not carry the libstdc++ from `/opt/kanso-gcc-13`.

## Owner

- Signs each lane's folder with `App-Store-Scripts-Tools-Packager/kpac-sign.sh` after reading
  its report; the check refuses the batch if anything fails.
- Uploads to 2026.4, removes `gcc14-runtime` from the catalog.
- Picks the freeze commit.
- Deletes `/data/kanso-keys` on the PC when the Iceweasel signing is done.
