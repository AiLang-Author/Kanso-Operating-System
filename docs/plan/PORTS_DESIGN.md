# PKG-001: KansoPorts, hpkg, static apps, and the AOS VFS

Historical. The HaikuPorts fork described here is gone: apps now live in the
Kanso App Store repo, one folder per app, with no HaikuPorts remote or history.

The shipping container for first-class native apps is KPac, specified in `docs/plan/KPAC.md`. The hpkg format and the `/var/kanso/packages` layout in this document are historical.

Part A only. No package kit, no converter, no sandbox, no guest.
The four decisions below are binding. The open choices are in
"Decisions to pick" at the end. Part B starts after those are picked.
`CLAUDE.md` stays as it is until then. The line "Native ELF, standard
dynamic linker" still describes the system linker and glibc.

The recommendation, argued below: port the 413 Kanso-native ports and
leave the other 3,147 alone; keep a Kanso-Ports fork and a small
recipe driver instead of KansoPorter; activate an hpkg by extracting
it and recording a `packages` / `applets` row, with no packagefs;
link the kits into each app and leave glibc, libstdc++, ICU and
libkanso shared; launch every ordinary app from the registrar into
its own mount namespace, with a file-panel choice as the grant.

## Binding decisions

1. **Fork HaikuPorts** and batch-fix its recipes. Keep Kanso GUI code.
   Remove workarounds that exist because Kanso has libroot instead of
   glibc and has no Linux kernel.
2. **Keep hpkg.** Kanso's package format stays the package format.
3. **Apps are statically compiled.** What "static" covers is the open
   question in section 4. The decision that apps are static, and that
   glibc is not the thing to freeze into them, is already made.
4. **Use the AOS VFS design** for install locations, capabilities and
   app sandboxes. The tables and the launch rule are in section 5.
   Kanso does not take AOS's UUID blob store. Kanso apps `open()` real
   files, and Kanso's schema already says files are the Linux
   filesystem.

## What was measured

Recipe sort: `src/kanso/tools/ports/classify_recipes.py`. Inputs were
HaikuPorts `afd0bcc` (shallow clone), Buildroot `87e979e4` (3,175
package names), and the Kanso Depot catalog
`__pkg/all-haikuports_x86_64-en.json.gz` (catalog stamp 2026-12-09
01:09 UTC, 9,954 items, of which 166 are `isNativeDesktop`). Output is
`docs/plan/ports-classify/summary.json` and `recipes.tsv`.

Link sizes: relinked objects from the HW worktree at `8e70d3e`
(lane/HW). This branch is `3928cbd`. The kit archives are the same
shape (static `libkanso_*.a`, shared `libbe.so`). Host g++ 13. Nothing
was installed and nothing was mounted. MediaPlayer is not in
`src/kanso` (75 C++ files still only under haiku-upstream), so the
third GUI app is ShowImage, plus Clock as a small app. The media kit
archive on that tree is 2,315,522 bytes and was not pulled into these
links.

Kanso package sources read at haiku-upstream `c8998989`. KansoPorter
read at `4d86e2a`.

## 1. Which recipes matter

HaikuPorts has 3,949 recipes in 3,560 port directories. A recipe is
**kanso-native** when any of these is true:

- The port lives in `kanso-apps`, `kanso-games`, `kanso-libs`,
  `kanso-misc` or `kanso-data`.
- The recipe name-checks `makefile_engine`, `kanso-g++`, `libqkanso`,
  `cairo-kanso`, `kanso-launcher` or `widget/kanso`.
- A `REQUIRES` token is a kit library (`lib:libbe`, `lib:libtracker`,
  `lib:libmedia`, and the rest of the kit list in the script). The
  match is a token, so `lib:libbeecrypt` and `lib:libmediahelpers` do
  not count. Almost no native app names `lib:libbe`: the `haiku`
  package provides it. BePDF's recipe requires `haiku`, `libbz2`,
  `libfreetype`, `libpng16` and `libz`, and builds with
  `makefile_engine`.
- A patch adds a Kanso GUI type (`BApplication`, `BWindow`, `BView`,
  …) or a Kanso backend file. VLC's patchset has a real `BWindow`.
  QEMU's has a real `BApplication`. These are backends, not accidents.
- Kanso Depot sets `isNativeDesktop` on the port. That flag alone
  adds `mozc` and `jezziku`. Depot's flag is a catalog bit, not a
  substitute for the recipe scan: Iceweasel is native in the recipe
  sense and Depot leaves `isNativeDesktop` false.

Otherwise, if the port name or the upstream name matches a Buildroot
package (plus a short alias list: `libpng16` → `libpng`, `qt6-base` →
`qt6`, `curl` → `libcurl`), the recipe is **buildroot**. The rest are
**posix-port**: Linux software Buildroot does not package, whose
Kanso recipe exists to get it through libroot.

| Bucket | Recipes | Ports |
|---|---:|---:|
| kanso-native | 432 | 413 |
| buildroot | 782 | 610 |
| posix-port | 2,735 | 2,537 |
| Total | 3,949 | 3,560 |

Of the 413 native ports, 51 are hybrids and 13 are `kanso-data`
(wallpapers, soundfonts, the user guide, CA certificates). A hybrid
is a native port that Buildroot already builds (`qt6-base` → `qt6`,
`vlc` → `vlc`) or a Kanso backend patched onto an upstream tree
outside the `kanso-*` categories (Iceweasel's `kanso-launcher`,
Firefox, Floorp, mplayer). The GUI patch is the part that matters.
The library or the browser engine is not a KansoPorts project.

First-party apps are not in this table. StyledEdit, Tracker,
ShowImage, Terminal and MediaPlayer live in the Kanso tree and are
already under `src/kanso`. KansoPorts is third-party software.

Native ports by category, top of the list: `kanso-apps` 262,
`kanso-misc` 30, `kanso-games` 23, `kanso-libs` 14, `kanso-data` 13,
then `www-client` 8 and a long tail of one to seven.

**Recommendation.** KansoPorts contains the 413. The 610 Buildroot
ports are dropped. The 2,537 posix-ports are dropped too. If Kanso
wants one of those (GIMP, Inkscape, Krita, LMMS and ScummVM are in
that set, at Depot prominence 100), it is a Buildroot package, not a
forked Kanso recipe. Kanso Depot marks 64 of the posix-ports as
desktop apps at prominence 100 or 300. That list is a Buildroot
shopping list, not a porting list.

### Top 50 by user value

Sort key, applied to native ports: Depot `prominenceOrdering`
(100, then 300, then 1000), then Depot's native-desktop flag, then
whether the recipe `PROVIDES` an `app:`. Prominence is Depot's
ordering, not a download count. The catalog has no view counters.
The full rows are in `summary.json`.

| # | Port | Prominence | Depot native | Hybrid | Summary |
|---|---|---:|---|---|---|
| 1 | 2048 | 100 | yes | | The tile-matching game 2048 |
| 2 | 8dock | 100 | yes | | App and file launcher |
| 3 | a_book | 100 | yes | | A small calendar with reminders |
| 4 | aceofwands | 100 | yes | | A tarot card reading application |
| 5 | alivejournal | 100 | yes | | A LiveJournal client |
| 6 | armyknife | 100 | yes | | Metadata editor for audio and MPEG |
| 7 | artpaint | 100 | yes | | Native painting and image editing |
| 8 | beam | 100 | yes | | E-mail client |
| 9 | becasso | 100 | yes | | Paint and imaging |
| 10 | beezer | 100 | yes | | Archive manager |
| 11 | bepdf | 100 | yes | | PDF viewer |
| 12 | bepodder | 100 | yes | | Media aggregator |
| 13 | beshare | 100 | yes | | File sharing and chat |
| 14 | beton | 100 | yes | | Music player and tag editor |
| 15 | cantus | 100 | yes | | Synced-lyrics music player |
| 16 | capitalbe | 100 | yes | | Finance manager |
| 17 | clipdinger | 100 | yes | | Clipboard history |
| 18 | emailviews | 100 | yes | | Query-based e-mail client |
| 19 | feedgator | 100 | yes | | Feed reader |
| 20 | genio | 100 | yes | | Kanso IDE |
| 21 | globe | 100 | yes | | Web editor |
| 22 | haiqr | 100 | yes | | QR generator |
| 23 | jezziku | 100 | yes | | JezzBall-style puzzle |
| 24 | koder | 100 | yes | | Code editor |
| 25 | medo | 100 | yes | | Media editor |
| 26 | pe | 100 | yes | | Programmer's editor |
| 27 | quicklaunch | 100 | yes | | Application launcher |
| 28 | renga | 100 | yes | | XMPP client |
| 29 | sum_it | 100 | yes | | Spreadsheet |
| 30 | tipster | 100 | yes | | Kanso usage tips |
| 31 | wonderbrush | 100 | yes | | Vector and bitmap editor |
| 32 | firefox | 100 | | backend | Firefox, Kanso backend |
| 33 | floorp | 100 | | backend | Firefox fork, Kanso backend |
| 34 | minimizeall | 100 | | | Minimize-all shortcut |
| 35 | vlc | 100 | | buildroot:vlc | VLC, Kanso interface patch |
| 36 | ale | 100 | | | Constraint-layout editor |
| 37 | mplayer | 100 | | backend | mplayer, Kanso GUI patch |
| 38 | 2pow | 300 | yes | | 2048 clone |
| 39 | album | 300 | yes | | Image organiser |
| 40 | beae | 300 | yes | | Audio editor |
| 41 | bespider | 300 | yes | | Spider solitaire |
| 42 | bevexed | 300 | yes | | Puzzle |
| 43 | blogpositive | 300 | yes | | Blogging |
| 44 | catkeyseditor | 300 | yes | | Catkeys translator |
| 45 | clockwerk | 300 | yes | | Compositor |
| 46 | criticalmass | 300 | yes | | Puzzle game |
| 47 | einsteinium | 300 | yes | | App and service monitor |
| 48 | flyingtroll | 300 | yes | | Local documentation browser |
| 49 | nightandday | 300 | yes | | Desktop color changer |
| 50 | remember | 300 | yes | | Event reminders |

Iceweasel ESR is the same kind of hybrid as Firefox and is not in
this fifty because Depot ranks it at prominence 1000. G33 already
owns that port. Beam and emailviews overlap G29. Medo, beton, cantus,
beae and clockwerk wait on the media lane.

### Bring-in order

The first ports are the easiest Kanso-native recipes, not the top of
the Depot list above. Easiest means a recipe whose `REQUIRES` is only
`haiku`, that builds with `makefile_engine`, and whose patch set is
empty because the upstream is already Kanso code. There are 152 of
those. Media, network, and add-ons wait even when the recipe names no
extra library. BeMines is the first of that kind: it includes
`FileGameSound.h`, and the game kit is not ported. `BObjectList`'s
two-argument constructor is also gone.

BeOhms (public domain, two translation units) and Kanso2048 (MIT,
four translation units; `WindowBoard.cpp` includes `NumberView.cpp`)
compile against the current kit headers. The only source edit is
`int main` in BeOhms. They live in `src/kanso/apps/beohms` and
`src/kanso/apps/kanso2048`. They are not linked into an image yet.

The Depot-value ten below stays the later batch, once the small ones
have shaken out the recipe driver.

### Proposed later ten

Taken from the fifty above, skipping hybrids and apps another lane owns:

| Port | Why this one |
|---|---|
| BePDF | Documents. freetype, libpng and zlib are selected in the Buildroot config. The recipe also requires bzip2, which is not selected yet. |
| ArtPaint | The native paint program. |
| WonderBrush | Vector and bitmap, the other graphics tool people name. |
| Koder | Code editor, a normal document app for the file-panel grant. |
| Pe | Second editor, small, same grant path. |
| Genio | IDE. Exercises a directory grant rather than one file. |
| Sum-It | Spreadsheet. A second document type. |
| Clipdinger | Clipboard history. Small, and it crosses apps. |
| BeShare | Chat and file sharing. The net capability has to say no. |
| Renga | XMPP. Same net question, a real protocol. |

## 2. The fork and the converter

**Where the fork lives** is decided. It is
`https://github.com/AiLang-Author/Kanso-Ports`, a full-history
clone of HaikuPorts, checked out at `~/Kanso-Ports`. `origin` is
that repository. `upstream` is haikuports/haikuports, with pushes
disabled. The Kanso tree does not vendor the recipes. Upstream
files stay untouched so a later fetch still merges. BeOhms and
Kanso2048 are copied under `src/kanso/apps` so they build with the
kits before that checkout and the recipe driver exist.
The converter writes a `kanso/` overlay next to each port: a rewritten
recipe and the patches it decided to keep.

**KansoPorter or a small driver.** KansoPorter at `4d86e2a` is 11,711
lines of Python. `Port.py` is 1,701 of those and `ShellScriptlets.py`
is 1,071. The scriptlets assume a Kanso chroot: `packageEntries`,
`$portPackageLinksDir`, `haiku_devel`, `checkedUnmount`. That is
packagefs. Porting the driver means replacing the chroot, the
activation and the solver, which is most of why KansoPorter is large.

What the native recipes actually call, counted as recipes that mention
the helper:

| Helper | Native recipes | All recipes |
|---|---:|---:|
| makefile_engine | 280 | 280 |
| addAppDeskbarSymlink | 278 | 926 |
| packageEntries | 45 | 1,709 |
| cmake | 39 | 1,232 |
| addResourcesToBinaries | 38 | 554 |
| prepareInstalledDevelLibs | 26 | 663 |
| fixPkgconfig | 18 | 1,046 |
| runConfigure | 10 | 1,007 |
| meson | 5 | 163 |

The native set is makefile-engine apps plus a deskbar symlink. The
POSIX-port set is autotools and CMake. A Kanso driver that only builds
the 413 does not need `fixPkgconfig` for a thousand libraries.

**Recommendation.** A small driver in `src/kanso/tools/ports/`:

- Read the recipe the way the classifier already reads assignments.
  Do not execute the recipe shell to discover `REQUIRES`.
- Map `REQUIRES` / `BUILD_REQUIRES` names to a Buildroot package or to
  another KansoPorts package. `haiku` and `haiku_devel` map to the
  Kanso sysroot. `makefile_engine` maps to a Kanso make include that
  compiles with the same flags as `cmake/KansoApps.cmake`.
- Run `BUILD()` / `INSTALL()` with the Buildroot toolchain and
  `PREFIX` set to a staging directory. The package records paths
  relative to it (PKG-002). The recipe's deskbar symlink is not
  packaged: it points outside the package, which PKG-002 refuses.
  The converter turns it into a `kanso:category` attribute, and the
  installer creates the Deskbar entry.
- Patch filter, per file, on the native ports only. Those 413 ports
  have 132 patch files: 346 hunks that add Kanso GUI, 772 that match
  the POSIX patterns (`__KANSO__`, libroot, `/boot/system`,
  `find_directory(`), 28 that match both, and 6,345 that match
  neither. The neither set is build-system noise inside patches that
  also contain a real change. The rule is by file, not by hunk: keep
  a file that has a GUI hunk, drop a file that has only POSIX hunks,
  and print a file that has neither so a person can look at it. A
  file with both is kept and the POSIX hunks are listed in the report.
- Batch mode writes one report: ports converted, files kept, files
  dropped, files left undecided. It does not stop on an undecided file.

The 6,345 neither-hunks are why the filter is not "classify every hunk
and rewrite it". Rewriting hunks inside a GUI file will break the
patch. Keeping the file is the safe action. The POSIX-only files are
the ones that go.

## 3. hpkg on Linux

The format is a container (header, heap, TOC, package attributes),
magic `hpkg`, version 2.1, zlib or zstd. Repositories are the cousin
file with magic `hpkr`. Checksums are the `package:checksum` attribute,
sha256. This Kanso tree has no signature field in the package kit.
Kanso publishes `repo.minisig` beside the `repo` file (minisign).
Ticket 17331, still open as of 2026, is "pkgman should check that
signature". The bytes to trust are the minisig over the hpkr, then
the sha256 inside it over each hpkg.

The package kit under `src/kits/package` is about 25,000 lines, 90
C++ files, and it is userland. The `package` CLI is 2,677 lines
(`create`, `extract`, `list`, `info`, `checksum`, `add`, `dump`,
`recompress`). `pkgman` is 2,721 lines and talks to `package_daemon`.
`packagefs` is a kernel file system, 10,713 lines, mounted over
`/boot/system` and `~/config`. It unions every activated hpkg into
one read-only tree and exposes the TOC attributes as filesystem
attributes. Kanso already stores those attributes as xattrs in the
`user.kanso.` namespace (`fs_attr_xattr.h`).

The guest kernel at `kanso-br` (`linux-6.6.18/.config`) has
`CONFIG_NAMESPACES`, pid, net, ipc, uts, and `CONFIG_SECCOMP`. It
does not have `CONFIG_USER_NS`, `CONFIG_OVERLAY_FS`, `CONFIG_FUSE_FS`,
`CONFIG_SQUASHFS` or `CONFIG_EROFS_FS`.

| Activation | What it costs | What it gives |
|---|---|---|
| Port packagefs to FUSE | A boot-critical daemon and `CONFIG_FUSE_FS`. About 11,000 lines of kernel filesystem rewritten as a FUSE loop. Attributes map onto the xattrs Kanso already has. | The Kanso union, read-only, one mount. Boot waits on the daemon. A second filesystem story next to the AOS tables. |
| Extract, plus a database row | The `package` extract path, xattrs written as `user.kanso.*`, a row in `packages` and one `applets` row per binary. Atomicity is extract-to-`prefix.new`, commit the rows, rename. Rollback is keeping `prefix.prev` until the next boot. | The same bytes Kanso would have mounted. `find_directory` and Deskbar already have the paths. No new filesystem. Uninstall is delete the prefix and the symlinks the row lists. |
| Convert each hpkg to squashfs or erofs and stack them | `CONFIG_SQUASHFS` or `CONFIG_EROFS_FS`, plus `CONFIG_OVERLAY_FS`. A conversion step. Overlay's lower-dir list gets long: a Kanso system has hundreds of packages, and the colon-separated lowerdir has a practical limit. | Read-only packages, fast verify, ugly boot once the stack is large. Attributes survive if the image format stores xattrs. |
| One overlay of extracted trees | Same extract as the second row, then one overlay (read-only lowers, discarded upper) instead of a symlink farm. Still needs `CONFIG_OVERLAY_FS`. | A single mount that looks like `/boot/system`. The layer limit remains if each package is its own lowerdir. One merged lowerdir is just the extract tree again. |

**Recommendation.** Extract, and record the row. This is the same
decision as section 5: the catalog is the activation record, not a
kernel mount.

**Settled by PKG-002 (`PACKAGES.md`).** Activation is extract plus
rows, as recommended here, but the layout described in earlier drafts
of this section (one prefix per package under `/usr/lib/kanso`,
`prefix.new` / `prefix.prev`, symlinks into `/usr`) is replaced:

- Files are stored once, in a blob cache keyed by content, mode and
  xattrs.
- Each version is an immutable directory of hard links to blobs, at
  `/var/kanso/packages/<system|home/uid>/<name>/<version>/`. A
  `current` symlink selects the active version, and switching it is
  one `rename()`.
- Entry points are symlinks in `/var/kanso/packages/bin` and
  `/var/kanso/packages/apps` that point through `current`.
- Everything lives on the persistent filesystem, so packages survive
  an A/B image switch. Nothing is written under `/usr`.

`find_directory(B_PACKAGE_LINKS_DIRECTORY)` returns
`/var/kanso/packages/system`. The file list is `package_files`, so
uninstall knows what to remove.

`pkgman` becomes a Kanso tool on top of the ported reader and writer.
It reads an hpkr, checks `repo.minisig` against a key shipped in
`/usr/share/kanso`, checks sha256, and solves with Buildroot's
libsolv (the package exists; it is not selected). The solver sees
KansoPorts packages only. Buildroot packages are the base system and
are not solvable units. There is no `package_daemon` and no packagefs
mount. Installing a package is a database transaction plus the rename
of the package's `current` symlink (PKG-002).

G32's kernel fragment does not need FUSE, squashfs or erofs for this.
Section 5 does ask G32 for `CONFIG_USER_NS` and `CONFIG_OVERLAY_FS`.
The overlay is the per-app sandbox, not the package store.

## 4. What "static" covers

Today an app is two files. `kanso_port_program` builds a shared module
`lib/kanso/apps/<Name>.so` linked to `libbe.so`, and a thin executable
that calls `kanso_app_main`. That split exists so `load_add_on` can
map the module. A PIE executable cannot be dlopened. Deskbar's
replicant path depends on one `BView` typeinfo: the cmake comment on
`-Bsymbolic-functions` says data symbols stay interposable so
`dynamic_cast` of a replicant view still sees libbe's `BView`.

Objects were relinked with `--start-group` over the kit archives
(support, storage, app, interface, locale, icon, agg, the filtered
shared archive, tracker, translation, textencoding) plus the three
shared objects libbe's link leaves out of the archive (`QueryFile`,
`IconButton`, `BitmapButton`). libkanso stayed `libkanso.so`. The
linker pulled only the archive members the app referenced. Sizes are
stripped.

Recommended link (kits static, libstdc++ / glibc / ICU / libkanso dynamic):

| App | This link | Dynamic private bytes today |
|---|---:|---:|
| StyledEdit | 5,141,080 | module 197,704 + exe 18,312 |
| Tracker | 4,985,496 | exe 19,096; the body is shared `libtracker.so` |
| ShowImage | 5,272,912 | module 408,248 + exe 17,936 |
| Clock | 5,001,848 | module 52,104 stripped; the thin executable is 82,728 unstripped |

Shared, once, stripped, on the same tree:

| Library | Stripped bytes |
|---|---:|
| libbe.so | 6,188,256 |
| libtracker.so | 2,851,936 |
| libtranslation.so | 356,616 |
| libbnetapi.so | 571,208 |
| libkanso.so | 1,452,360 |
| 51 app modules | 10,752,080 |

Kits plus the 51 modules are about 20.1 MB. Fifty-one apps at the
measured 5.0–5.3 MB, with libkanso still shared and `libbe.so` still
shipped for replicants, is about 260 MB plus that 6.2 MB. That is
about thirteen times the current kit-and-app bytes.

Static libstdc++ as well, ICU still shared (the process still loads
`libstdc++.so` because `libicuuc.so.74` needs it):

| App | Stripped |
|---|---:|
| StyledEdit | 6,612,336 |
| Tracker | 6,460,848 |
| ShowImage | 6,744,176 |

`readelf -d` on the static-libstdc++ StyledEdit does not list
`libstdc++.so.6`. `ldd` still shows it, through ICU. Two C++ runtimes
in one process, with `icu::UnicodeString` crossing the boundary, is a
real break. Static ICU removes the second runtime. StyledEdit linked
that way (`-static-libstdc++`, static `libicui18n` / `libicuuc` /
`libicudata`, dynamic glibc and libkanso) is 41,096,736 bytes
stripped, and its NEEDED list is `libkanso.so`, `libm`, `libc`,
`ld-linux`. `libicudata.so.74` is 30,795,392 bytes as one shared file.
Fifty-one copies of a 41 MB app are about 2 GB.

Fully static glibc does not link. There is no `libkanso.a`. Feeding
libkanso's 34 objects to `-static` dies on a multiple definition of
`__libc_argc` and `__libc_argv` (`process_args.cpp` against
`libc.a(init-first.o)`). The same link warns that `dlopen` in
`load_add_on` and `getpwuid_r` in `home_dir()` need the shared glibc
from the link machine at runtime. A 20-line static probe on this host
did resolve `getpwuid` (it opened `/etc/nsswitch.conf` and
`/etc/passwd`; this host's passwd line is `files systemd`) and its
`dlopen("libm.so.6")` loaded `ld-linux`, `libc.so.6` and `libm.so.6`.
A static binary that calls `dlopen` is not static. Translators, media
plugins and replicants are `dlopen`.

**Recommendation.**

- The app executable statically links the kit archives it references.
  The thin module plus the executable becomes one PIE. glibc stays
  dynamic. libkanso stays dynamic (it is the platform runtime, and it
  is the place `getpwuid_r` and `dlopen` live). ICU stays dynamic, one
  31 MB `libicudata` for the image. libstdc++ stays dynamic so the app
  and ICU share one C++ runtime. zlib stays dynamic.
- A kit fix rebuilds every app. That is the same rebuild Buildroot
  already does for a library bump. The driver records the kit version
  the package was built against. A new kit version marks every
  KansoPorts package stale, and the next image build relinks them.
  There is no binary patch for a static app.
- Add-ons that subclass a kit type cannot be dlopened into that
  executable. Their `BView` / `BTranslator` / `BMediaNode` would be a
  second typeinfo. Two shapes cover them:
  - **Translators and media plugins are their own programs**, static
    like any other app, fed buffers over a socket and a memfd. The
    media lane is already splitting codecs into worker processes.
    A translator hpkg installs a program, not a `.so`. The app's
    translation kit talks to it. G21's fifteen translator modules
    become programs when this lands.
  - **Replicants stay a shared object**, and Deskbar links `libbe.so`
    dynamically so the shelf and the replicant share one typeinfo.
    `libbe.so` remains on the image for that reason. Ordinary apps
    do not link it. Tracker's desktop shelf is the same exception if
    it hosts replicants; the Tracker executable can stay static and
    the shelf can be the shared module Deskbar already is.
- Servers (app_server, registrar, input_server, net_server) are not
  apps. They stay as they are, supervised by Init, and they talk to
  apps over IPC. Static versus shared does not change that.

`CLAUDE.md` changes only after this section is accepted. The new line
would say: apps statically link the kits; glibc, libstdc++, ICU and
libkanso stay dynamic; `libbe.so` stays for replicants and Deskbar.

## 5. The AOS VFS on Kanso

### What AOS has, and what Kanso has

`SANDBOX_JAIL.md` (checked there on 2026-10-03, and the files match
now): v0 directories exist. Init creates
`/data/sandboxes/{chrome,grok}/{home,tmp}` and the schema seeds two
`sandboxes` rows. v1 (mount namespace) and v2 (FUSE over FileTree) are
not wired. The kernel config that document names still has
`CONFIG_USER_NS`, `CONFIG_OVERLAY_FS` and `CONFIG_FUSE_FS` unset.
FileTree is only called from its test. The `capabilities` table does
not exist. v0 is a convention. A process can still `open("/etc/passwd")`.

AOS tables, from `Schema.ailang`:

- `packages` — name, version, category, binary path, installed, depends.
  No ACL columns.
- `applets` — `(package, name, path)`. A catalog of what exists.
- `sandboxes` — `(id, package, root_path, kind)`. The principal.
- `files` — FileTree directory index. Blobs live under `/data/blobs`.
- `capabilities` — not created. The document's shape is
  `(principal, object, verb)` with verbs read, write, exec, net.

Kanso's `src/kanso/init/Schema.ailang` creates `services` and
`service_status` only. The comment at the top says the AOS tables for
the virtual file store, users, sessions, packages and sandboxes are
not created, because Kanso users are glibc and files are the Linux
filesystem. Registrar, app_server, input_server, Tracker and Deskbar
are service rows. Registrar is `run_as` root.

Launch today is not inside the registrar process. `BRoster::_LaunchApp`
(`Roster.cpp`) pre-registers with the registrar and then calls
`load_image`, which forks and `execve`s in the client
(`Thread.cpp`, `ExecSuspended`). A sandboxed parent cannot build a
wider mount namespace for its child. The spawn has to move to a
process that is outside every app jail.

`BFilePanel` runs in the calling app (`kits/tracker/FilePanel.cpp`).
It lists directories with the storage kit and sends the selection
back to the app. On Kanso that selection becomes `B_REFS_RECEIVED`.

`find_directory` already has the install paths (`paths.cpp`):
system data `/usr/share/kanso`, apps `/usr/share/kanso/apps`,
packages `/usr/share/kanso/packages`, package-links
`/usr/lib/kanso/package-links`, user data `~/.local/share/kanso`,
user config `~/.config/kanso`. PKG-002 moves package-links to
`/var/kanso/packages/system`, off the image.

### What Kanso keeps from AOS, and what it does not

Keep the catalog and the capability triple. Keep the split between
user-visible files and program-private bytes. Keep "the display
prompts, the supervisor enforces". Keep "no systemd, no logind, no
D-Bus".

Do not move user documents into `/data/blobs`. Kanso apps speak
`open()`. Kanso's files stay on the Linux filesystem. Program-private
data (settings, caches, temp) goes under `/data/sandboxes/<id>/` and
is not a Tracker folder. User documents stay in the home directory
and enter the jail only through a grant.

v2's FUSE projection of FileTree is an AOS tool for programs that
cannot be given a real directory. Kanso's v1 does not need it. A
granted path is bind-mounted into the jail. Revoking it takes effect
at the next launch. A FUSE that checks the capability on every
`open()` is the later step, and it wants `CONFIG_FUSE_FS`, which v1
does not turn on.

### Install locations

An activated hpkg's prefix is its active version directory, reached
through `current` (section 3 and PKG-002). The `packages` row records
the name, version, `system` or `home`, the owner, and the state.
`package_files` records every file, and the entry symlinks.
`applets` records each user-facing binary: package, Deskbar name,
path inside the prefix. Deskbar and `BRoster::_ResolveApp` read
`applets` first and the directory scan second, so a package that is
installed but not activated does not appear, and a path that moved
still resolves.

Home and system are the two Kanso locations
(`B_PACKAGE_INSTALLATION_LOCATION_SYSTEM` and `_HOME`). System is
the administrator's location, `/var/kanso/packages/system`. Home is
`/var/kanso/packages/home/<uid>`, readable only by that account. It
sits beside the blob cache, not under `~`, because hard links need one
filesystem and because blobs stay root-owned (PKG-002). The sandbox of
an app sees both locations read-only. It does not see another user's
home packages.

### One sandbox per launch

`be_roster->Launch` sends the request to the registrar. The registrar
asks Init. Init is pid 1 and already owns the service table. The
child:

- `unshare`s a mount namespace and a user namespace, with the uid map
  set to the session user. That needs `CONFIG_USER_NS`. Doing the
  setup as host root and then `setuid` works without it, and it
  leaves a window where the child is host root. The user namespace
  closes that window.
- Bind-mounts the app's version directory and its dependencies'
  version directories read-only, resolved through `current` when the
  app launches, so a running app is pinned to one version. Also
  bind-mounts the entry links those packages published (apps,
  add-ons, fonts) and the minimal `/etc` a glibc program reads:
  `nsswitch.conf`, `passwd`, `hosts`, `resolv.conf`, `machine-id`).
- Bind-mounts `/data/sandboxes/<id>/home` on `$HOME` and a tmpfs on
  `/tmp`.
- Optionally overlays a discarded tmpfs upper on the read-only
  system tree so a write to the install prefix does not change the
  package. That needs `CONFIG_OVERLAY_FS`. Without the overlay, the
  read-only binds already reject the write.
- Bind-mounts each granted user path at the same path the app expects.
- Drops the bounding set (`CAP_SYS_ADMIN`, `CAP_NET_RAW`, and the
  rest) and execs the static binary.

Nothing else is mounted. `/home`, other sandboxes, and the host's
`/usr` outside the package union are not there. An `open()` of an
ungranted document fails with `ENOENT`.

The principal is the sandbox id, one per (package, session), reused
across launches so grants survive. Each launch still gets a fresh
mount namespace built from the current rows.

Tracker, Deskbar, app_server, input_server and the registrar are the
shell. They are Init services and they are not put in this jail.
Tracker has to see the user tree or it cannot be the file manager.
A shell flag on the `packages` row records that. Every other applet
gets the jail.

### Capabilities

Stored in a new `capabilities` table. Kanso's schema gains
`packages`, `applets`, `sandboxes` and `capabilities`. It does not
gain `files`.

```
principal   sandbox id
object_kind path | device | net | applet
object      the path, the device node, "net", or an applet name
verb        read | write | exec | net | talk
```

`exec` is "this sandbox may launch that applet". `talk` is "this
sandbox may send a `BMessenger` to that applet". `net` has an empty
object. Devices are `camera` and `microphone` (the nodes, not a
capability bit on the package).

Default rows at install, written by the installer, not prompted:

- read and exec on the app's own prefix and its dependency prefixes
- read and write on its private home
- read on fonts and the system data the kits look up
- talk to registrar, app_server, input_server and Tracker

No net, no camera, no microphone, no user documents.

**The file panel is the grant.** `BFilePanel`, running in a jailed
app, cannot list the home directory because it is not mounted. The
panel's listing and the dialog move to Tracker, which can see the
files. The user picks a file. Tracker asks Init to insert a
`read` or `write` row and to bind-mount that path into the caller's
namespace, then posts `B_REFS_RECEIVED` as it does today. A
double-click in Tracker is the same grant: the `entry_ref` on the
launch message is a read row created before exec. The app finds the
path where it always did, because the mount put it there.

**app_server prompts for everything that is not a file.** Net, camera,
microphone, and "talk to this other app" are Allow/Deny on the glass,
because app_server owns it. The choice is a row. Init enforces it:
the net namespace stays empty until the net row exists; the device
node is bind-mounted only when the device row exists; the registrar
refuses a `BMessenger` to an applet with no `talk` row. Display code
does not open the file. Init does not draw the prompt.

Kanso software assumes it can message any running app and can walk
the whole disk. The disk half is the jail, and the file panel is how
existing apps keep opening documents without a new API. The
messenger half is looser on purpose for the first cut: `talk` to any
applet in the same session is granted at install, and the row is
there so it can be tightened later. Files, net and devices are
enforced from the first launch.

### Kernel, with G32

Add to the Kanso fragment, coordinated with G32 so the two lanes do
not edit the same lines blind:

- `CONFIG_USER_NS`
- `CONFIG_OVERLAY_FS`

Leave FUSE, squashfs and erofs off until a later decision asks for
them. seccomp is already on. The bounding-set drop is the v1
restriction. A seccomp profile that blocks `mount`, `ptrace` and
`unshare` in the child is part of the same launch path, after the
namespace is built.

## Recommended combination

1. KansoPorts is the 413 native ports. Hybrids keep their Kanso GUI
   patch and take the rest from Buildroot or from G33. The 610
   Buildroot ports and the 2,537 posix-ports are not forked.
2. The fork is its own repository, upstream remote intact, converter
   output in a `kanso/` overlay. The driver is a small reader plus
   the Kanso makefile-engine include. KansoPorter is not ported.
3. hpkg stays the file format. Activation is extract, xattrs in
   `user.kanso.*`, and `packages` / `applets` rows. PKG-002 sets the
   layout: a content-addressed blob cache, immutable versioned
   directories, and a `current` symlink, all on the persistent
   filesystem. `pkgman` checks minisign and sha256 and solves with
   libsolv. No packagefs, no package daemon.
4. Apps statically link the kits they reference. glibc, libstdc++,
   ICU and libkanso stay dynamic. A kit change rebuilds the image's
   apps. Translators and media plugins become programs. Replicants
   stay shared objects against a shared `libbe.so` that Deskbar
   links.
5. Every ordinary `Launch` is a fresh mount namespace built by Init
   at the registrar's request. The principal is the sandbox. A file
   panel choice or a Tracker double-click is a path grant. app_server
   prompts for net and devices. Init bind-mounts and drops the
   bounding set. Tracker and Deskbar stay outside the jail. User
   documents stay on the Linux filesystem.

## Decisions to pick

1. **Activation.** Settled by PKG-002: extract plus catalog rows,
   stored as blobs and activated as versioned directories. FUSE
   packagefs is not built.
2. **libstdc++.** Dynamic, so one runtime with ICU, or static
   together with ICU at about 41 MB per app. The recommendation is
   dynamic. Static kits are not in question.
3. **Add-ons.** Translator and media-plugin programs plus a shared
   `libbe.so` for replicants, or keep `dlopen` and therefore keep
   shared kits for any app that loads an add-on. The second choice
   means those apps are not static.
4. **The 2,537 posix-ports.** Leave them out, and add a Buildroot
   package only when someone names one, or import the Depot
   prominence-100 desktop ones (GIMP, Inkscape, Krita, and the rest
   of that 64) as Buildroot packages now.
5. **Messenger policy.** `talk` granted inside the session from the
   start, or prompted per app. Granting it matches Kanso software.
   Prompting it breaks apps that message each other until the user
   has clicked through.
6. **Shell exception.** Tracker and Deskbar outside the jail, or the
   same jail with a standing grant on the whole home directory. The
   standing grant is shorter to explain and easier to escape.

Part B, after the picks: the package kit and the `package` tool, the
converter, the chosen activation, and the ten apps above built
static, installed from hpkg, launched in a sandbox, with one grant
through a file panel. Tests are the ones in the lane file. Nothing
is installed on the host.
