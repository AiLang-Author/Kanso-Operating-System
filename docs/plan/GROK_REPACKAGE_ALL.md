# Grok brief: shared library packages, and repackaging every app against them

Read `docs/plan/PACKAGE_DEPENDENCIES_STUDY.md` (the owner's decisions) and
`docs/plan/DEPS_PHASE1_REPORT.md` (the duplicate table) first.

## What is proven (2026-12-20, dev VM, eb17e05)

Claude tested the package manager end to end with four signed test
packages on the kansoos.com `test` channel:

- `kpac install kpac-test-hello` planned and installed the library it
  needs in one transaction: `install kpac-test-libhello1 1.0.0
  dependency`, `install kpac-test-hello 1.0.0 user`, `OK`. The program
  loaded the library and ran.
- A second program reused the library.
- Removing the first program kept the library.
- Removing the second program removed the library in the same step ("nothing
  else uses it").
- A conflicting package was refused with the reason, and nothing changed.
- An unsigned package was refused ("not signed by the Kanso key").
- A wrong password was refused.
- Downloads are compared with the catalog's sha256 (`transaction.cpp`
  ~1209).
- No system file was left owned by an account.

The solver, the helper transaction, `kpac install/remove/update/plan` and
orphan removal all work. What is missing is a place to put shared
libraries, and a tool that records dependencies between packages.

## Part 0: fixes found while testing (do these first, one commit each)

1. **The install helper is not supervised.** `scripts/kanso-boot.sh` starts
   `kpac-activate --helper` once, and nothing restarts it. If it dies,
   nothing can be installed until a reboot.
   - Make it an Init service row in `src/kanso/vfs/Schema.ailang`, with
     restart `always`, using `ON CONFLICT DO UPDATE` as the other rows do.
   - Remove the launch from `kanso-boot.sh`.
   - **Check:** kill the helper in the dev VM. It is back within seconds,
     and `kpac plan install btop` works.
2. **The dev loop loosens folder modes.** `scripts/kanso-dev.sh push`
   copies the staging folder's 0775 directory modes into the guest
   (`/usr/share/kanso` became 0775). Strip group and other write when
   copying (`tar --mode=go-w` or the equivalent).
   - **Check:** after a push, `find /usr /etc /pkg -xdev -perm -0020 -type d`
     prints nothing new.
3. **The base list includes plug-ins.** `base-provides` lists
   `so:filefuncs.so` and `so:fnmatch.so`, which are gawk extensions, not
   libraries. List only files under the library folders whose SONAME
   starts with `lib`, or skip known plug-in folders. Do not filter by a
   hand-written list of names.
4. **`kpac` takes one name per command.** Allow several:
   `kpac install a b c` as one transaction, and the same for remove. The
   helper already takes up to 64 files.
5. **Small messages:**
   - `kpac remove x` when x is not installed says "x is not installed",
     not "Nothing to change".
   - The helper log line "signature present, not enforced" comes from a
     check that is not the enforcing one. Remove it, or say which check
     it is.

## Part 1: the library package kind (phase 3 of the study)

- `kind lib` in `.kpac` metadata. A lib package may only install under
  `/usr/lib/kanso/lib/<package>/`. Add that prefix to `program_path_ok()`
  for packages of kind `lib`, and for nothing else.
- Folder: root-owned, 0755. `check-system-owner.sh` covers it.
- Programs find libraries through `RUNPATH`, set at pack time to the lib
  package's folder: `/usr/lib/kanso/lib/qt6-base/lib`. No `ld.so.conf`, no
  `LD_LIBRARY_PATH`.
- **jaild** bind-mounts `/usr/lib/kanso/lib` read-only into every jail.
  That is one directory, the same for every app. Check that a jailed app
  can read the libraries, and cannot write, create or rename anything
  there.
- **ABI major in the name** (owner's decision: side by side): `qt6-base`,
  `ffmpeg7`. A minor upgrade replaces the package in place. A new major is
  a new package.
- **Lib packages are installed system-wide** (`installed_by = 'system'`),
  and stay while any account's package needs them. This already works.

## Part 2: the dependency tool records dependencies between packages

`App-Store-Scripts-Tools-Packager/kpac-deps.sh` today treats a needed library that is not in base
and not in the package as an error, and treats everything under
`/usr/lib/kanso` as private. Change it:

- **`--repo-provides FILE`**: the provides of the library packages
  (generated from the built lib packages, or from the catalog). A
  `DT_NEEDED` found there becomes `requires so:<name> >= 0`.
- **A lib package's files** under `/usr/lib/kanso/lib/<package>/` are
  **public**: each `DT_SONAME` becomes `provides so:<name> = 0`. Every
  other private rule stays.
- **Bundling:** a program in an app package never bundles a library that a
  lib package provides. Anything else that is missing is still bundled.
- **`kpac-deps-check.sh`** runs over the full set: base, the lib packages
  and the apps. It fails on an unresolved require, and on a `so:` name
  provided by two lib packages.

## Part 3: the library packages

Build these from the Kanso-Ports recipes, in this order, each as its own
package:

1. **Qt 6, split along Qt's own modules** (owner's decision): `qt6-base`
   (Core, Gui, Widgets, Network, DBus, Concurrent, PrintSupport, Sql, Xml,
   and the platform plug-in Kanso uses), `qt6-svg`, `qt6-imageformats`,
   `qt6-declarative`, `qt6-multimedia`, `qt6-5compat`. Add others only when
   an app in the set needs them. Plug-ins go with the module they belong
   to.
2. **`ffmpeg7`** (avcodec, avformat, avutil, swscale, swresample, and the
   codec libraries they need).
3. **The rest of the duplicate table**, largest total first, that more
   than one app actually shares.
4. **`libxul`** (Iceweasel and Mail Hound): share it only if both are
   built from the same Gecko version and the same build options.
   Otherwise leave both bundled, and record why in the report.

Each library package:

- passes `kpac-deps-check.sh`;
- contains only its own libraries, plug-ins and data;
- carries the license files of what it ships.

## Part 4: repackage the apps

For every app package in the 2026.4 set (142 at the time of writing),
largest bundled duplicates first (Telegram, LibreOffice, the Qt apps,
the ffmpeg apps):

1. Rebuild or repack it with Part 2's tool against the Part 3 library
   packages. It keeps only the libraries no lib package provides.
2. **Version.** Give it a package revision so `kpac update` sees a newer
   package: `7.1.3-1` after `7.1.3`. First add a solver test that libsolv
   orders `7.1.3-1` after `7.1.3` with the evr comparison `kpac_solv`
   uses. If it does not, pick the form that it does order, and use that
   everywhere.
3. Native Kanso apps (libbe only) have no shared libraries beyond base.
   They only need the Part 2 tool run on them, which phase 1 already
   did. Do not change them otherwise.

## Part 5: checks, in the dev VM, on the test channel first

Put everything, unsigned, in `/home/bob/kanso-kpac-out/repack-2026.4/`.
The owner signs. Claude publishes to the `test` channel. Then, in the
dev VM with `/etc/kanso/depot-channel` set to `test` (root only; remove it
afterwards):

1. A fresh install of Telegram from the App Store shows the plan ("also
   installs: qt6-base, qt6-svg, ..., total ..."), installs it, and
   Telegram runs and opens its window.
2. LibreOffice then installs without downloading Qt again. Both run.
3. Remove Telegram: Qt stays, because LibreOffice needs it. Remove
   LibreOffice: the Qt packages are removed in the same step.
4. **Upgrade path:** install the old bundled Telegram 7.1.3 from 2026.4,
   switch to test, and run `kpac update`. Telegram 7.1.3-1 is installed
   with its library packages, and runs. The old bundled files are gone.
5. Run at least one jailed app that uses a lib package (Iceweasel if
   libxul is shared, otherwise a jailed Qt app). It runs inside its jail,
   and cannot write to `/usr/lib/kanso/lib`.
6. Run `kpac-deps-check.sh` on the whole set.
7. A size table: the total download for Telegram + LibreOffice +
   Iceweasel + Mail Hound, before and after.
8. `find / -xdev -uid 1000` outside `/users`, `/data`, `/home` and `/tmp`
   prints nothing.
9. `scripts/kanso-app-smoke.sh` for every repackaged GUI app.

Write the results, with screenshots, in
`docs/plan/REPACKAGE_REPORT.md`. Only after the owner reads it do the
packages go to 2026.4.

## Do not

- Do not sign, and do not touch `~/kanso-keys` or the passphrase. Do not
  add a test key.
- Do not publish to kansoos.com, either channel. Claude or the owner
  does that.
- Do not add `ld.so.conf` entries or `LD_LIBRARY_PATH`. Do not make
  `/usr/lib/kanso/lib` writable by anyone but root. Do not give jailed apps
  anything beyond read access to it.
- Do not change the trust rule: the helper decides only from signed
  files, the installed set, and `base-provides`. Never from the catalog.
- Do not upload a GitHub release image.

## Rules

- Commit as Ailang-author, bob@pop-os.lan, with no AI trailer. Stage named
  files only. Recipe changes go to Kanso-Ports on master.
- One function per operation; files around 2000 lines.
- Push each part's commits when its check passes, so the owner can test
  as it lands.
- Dev VM: `~/kanso-vm/kanso-dev.img`, root SSH on 127.0.0.1:2223, admin
  password `password`. Push with `scripts/kanso-dev.sh` only.
