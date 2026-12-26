# Grok brief: dependencies, phase 1 (packages record them) and phase 2 (the machine resolves them)

Read `docs/plan/PACKAGE_DEPENDENCIES_STUDY.md` first. The owner decided:

- Libraries install side by side by ABI major.
- Qt is split into modules.
- Orphaned libraries are removed automatically.

This brief has two phases. Do them in order, and commit phase 1 before you
start phase 2:

- **Phase 1** (Parts A–C): build side only.
- **Phase 2** (Parts D–H): the resolver, on the machine.
- Phase 3 (the `lib` kind and Qt) is a later brief.

Existing ports keep their bundled libraries until they are rebuilt, and
are migrated after phase 3.

## Goal

Every published `.kpac` states what it needs, generated from its ELF
files, instead of every one saying only `requires kanso_base >= 2026.4`.
And the base image states exactly what it provides, so those requirements
can be checked.

## Part A: the base image says what it provides

1. During the image build, after `check-system-owner.sh` (post-fakeroot,
   so it sees the final tree), write
   `/usr/share/kanso/base-provides`. One line per provide, sorted:
   - `kanso_base = 2026.4`. Take the number from `VERSION_ID` in the
     image's `/usr/lib/os-release`, never a second copy of it.
   - `so:<SONAME>` for every ELF shared object with a `DT_SONAME` under
     `/lib`, `/lib64`, `/usr/lib` (not `/usr/lib/kanso/apps`, which are app
     modules, not libraries) and `/usr/local/qt6/lib` if present. Read
     SONAMEs with the cross `readelf`, not with `ldconfig`.
2. The same file is written next to the images as
   `images/base-provides-2026.4.txt`, to publish with the release. Gemini's
   website check (phase 4) reads it.
3. `kpac_solv_ensure_base()` / `kpac_solv_report()` in `libkpac` keep
   working as they do now. This brief only adds the file. Loading it into
   the solver is phase 2.

## Part B: packages generate their requires and provides

Change every place that makes a `.kpac`:

- `App-Store-Scripts-Tools-Packager/kpac-port.sh`
- `cmake/KansoPackage.cmake` (`kanso_package`, and the app helper at
  ~line 455)
- any other producer, such as the scripts that pack Ardour, Iceweasel,
  LibreOffice and Mailhound. Find them all, and list them in the commit
  message.

For each ELF file in the package (executables and shared objects):

1. Read `DT_NEEDED`. Drop each name that is
   - in `base-provides` (as `so:<name>`), or
   - bundled in the same package (a file in the package with that
     SONAME).
2. Every name left over is an error that names the file and the library:
   the package would not run. Today `kpac-port.sh` bundles such libraries
   (`copy_lib`). Keep that bundling exactly as it is: in phase 1 every
   leftover library gets bundled, so the error should only fire for
   libraries that could not be found anywhere.
3. A shared object the package installs and that has a `DT_SONAME` adds
   `provides so:<SONAME>`. Bundled private libraries under the package's
   own `lib/` are **not** provided. They are private, behind
   `$ORIGIN/../lib`, and no other package may link to them. Mark them by
   their path; do not leave them out by guessing.
4. Keep `requires kanso_base >= 2026.4` on every package. Write the
   generated `so:` requires as `requires so:<name>` without a version.
   SONAMEs already carry the ABI major.

Put the generation in one shared tool, `App-Store-Scripts-Tools-Packager/kpac-deps.sh` (or a
small C++ tool next to `kpac` if a shell script gets slow on LibreOffice),
used by every producer. Do not keep a copy of the logic in each.

## Part C: a check over a whole set of packages

`App-Store-Scripts-Tools-Packager/kpac-deps-check.sh <base-provides> <dir of .kpac>`:

- Loads every package's provides and requires from `kpac info`.
- Prints each require that neither base nor another package in the set
  provides, and exits nonzero if there is one.
- Prints each `so:` name that two packages both provide. That is allowed,
  but list it, because phase 3 has to choose between them.
- Prints a size table: for each library bundled in more than one package,
  how many copies there are and their total size. This is the number that
  says what phase 3 saves. Qt is expected at the top.

## Phase 1 checks

- Rebuild the image. `base-provides` exists, is sorted, starts with
  `kanso_base = 2026.4`, and has `so:libc.so.6`, `so:libstdc++.so.6` and
  `so:libpq.so.5`.
- Repack every package that is published at kansoos.com today, using the
  new producers. `kpac-deps-check.sh` passes on the set. Report its
  duplicate and size tables in the commit message or a short
  `docs/plan/DEPS_PHASE1_REPORT.md`.
- `kpac info` on Ardour, Iceweasel and one `kpac-port.sh` CLI package
  shows the generated lines.
- Install three repacked packages in the dev VM with today's `kpac` and
  App Store. They install and run exactly as before. Phase 1 must not
  change any behaviour on the machine.
- `ctest` for libkpac and the packaging tests passes.

## Phase 1: do not

- Do not publish the repacked packages to kansoos.com. Give the owner the
  directory. The owner signs and publishes with the private key. Never
  touch the key or its passphrase.
- Do not change activation, the App Store, `kpac install`, jaild or
  `program_path_ok()`.
- Do not stop bundling libraries. That is phase 3, after the owner decides
  whether existing ports keep their bundles.
- Do not add `ld.so.conf` entries or `LD_LIBRARY_PATH`.
- Do not upload a GitHub release image. The owner is holding it.

# Phase 2: the machine resolves before it installs

Phase 2 changes kpac, the install helper (`kpac-activate --helper`, socket
`@kanso/kpac`) and the App Store (`src/kanso/apps/depot`). Today:

- The App Store, which runs jailed with network, downloads one `.kpac`.
- It sends `INSTALL <user>` / `PASS <password>` and the file's fd (over
  `SCM_RIGHTS`) to the root helper.
- The helper checks the signature and activates that one package.
- Our libsolv code (`libkpac/solv/pool.cpp`, `kpac_solv.h`) only reports
  what is missing from the installed set.

## The trust rule that shapes phase 2

The catalog from kansoos.com, and anything the jailed App Store sends, is
**untrusted**. It is only used to choose which files to download. The
helper decides only from what it can verify:

- the resolvables inside each signed `.kpac`;
- the installed set in PostgreSQL;
- `/usr/share/kanso/base-provides` (phase 1).

If a lying catalog makes the App Store fetch the wrong files, the
helper's own solve fails and nothing is installed. Nothing is installed
because the catalog said so.

## Part D: the solver library (`libkpac/solv`)

Add to `kpac_solv.h`, one function per operation:

- **`kpac_solv_pool_*`**: build a pool from three sources.
  - the system repo: `base-provides`, as a `kanso_base` solvable
    providing all of its lines. Replace the hard-coded
    `kanso_base = 2026.4` virtual solvable; keep it only as a fallback
    when the file is missing.
  - the installed repo: the `packages` and `package_resolvables` rows.
  - an available repo, from catalog rows or from opened `.kpac` files.
- **`kpac_solv_plan(pool, job, &plan)`** for these jobs:
  - install name;
  - remove name;
  - update all;
  - update name.

  It returns an ordered list of `{action: install|upgrade|remove, name,
  version, reason}`, or the problem as sentences ("qbittorrent needs
  so:libQt6Core.so.6, which no package provides").
- Install order: dependencies before what needs them. Remove order: the
  reverse.
- **Orphan removal (owner's decision: automatic).** Each installed package
  records why it was installed: `user` or `dependency`. Remove and update
  jobs use libsolv's clean-deps, so a package installed as a dependency
  that nothing installed needs any more is removed in the same plan.
  - Add the column `install_reason` to `packages` in
    `src/kanso/vfs/Schema.ailang`, defaulting to `user`, as an idempotent
    `ALTER ... ADD COLUMN IF NOT EXISTS`. Existing databases must upgrade
    on boot. Do not reset anything.
  - A package the user installs by name becomes `user`, even if it was a
    dependency before.
- **Library scope.** Packages that other packages need are installed with
  `installed_by = 'system'`, whoever's install pulled them in. A library
  stays while any account's installed package needs it. Count dependents
  across all accounts. The row security policies stay as they are: the
  helper is the bootstrap role and sees all rows.

## Part E: the helper takes a transaction

A new request on `@kanso/kpac`, keeping the existing `INSTALL`/`ACTIVATE`
working:

```
APPLY <user>
PASS <password>
JOB install|remove|update <name or *>
FILES <n>
```

The files' fds come over `SCM_RIGHTS`: `n` of them, at most 64. Then the
helper:

1. Authenticates exactly like `INSTALL`: peer credentials plus the
   password check. Reuse that code; do not copy it.
2. Verifies every file's signature and reads its resolvables **before**
   anything is staged.
3. Builds the pool (installed + base + the verified files only) and
   solves the job itself.
   - If the solve needs a package that was not sent, it replies
     `NEED <name> <op> <version>` lines, and changes nothing.
   - If the solve's plan uses a file that was not needed, that is fine:
     it is ignored.
4. Stages every install in order (activation already writes `.kpac-new`
   files), then commits them all. Then it removes in reverse order.
   - If any step fails, it rolls back everything this request staged or
     changed, and replies with the failing step.
   - A half-installed set must never be left behind. Test this by making
     the third of four packages fail.
5. Replies line by line, as it does today, ending with `OK` or `ERROR
   <sentence>`.

A dry-run request, `PLAN`, takes the same fields but needs no password and
changes nothing. It returns the plan or the `NEED` lines.

## Part F: the App Store and `kpac`

**App Store, Install / Remove / Update:**

1. Solve against the cached catalog with the same `kpac_solv` code, to
   know what to download.
2. Show the plan before anything happens: "Installing qbittorrent also
   installs: qt6-base 6.8.2 (48 MB), qt6-svg 6.8.2 (2 MB). Total 61 MB."
   Removing shows: "Also removes: qt6-svg (nothing else uses it)."
3. On confirm, download every file. Check each sha256 against the catalog
   as it arrives. A wrong file stops before the helper is asked.
4. Send one `APPLY` with all the fds. If it answers `NEED`, the catalog
   and the packages disagree: say so ("the catalog is out of date, try
   again later"), and do not retry in a loop.
5. Show progress for each package, and refresh Installed/Updates once at
   the end.

Also in the App Store:

- The details of a package another package needs list who needs it
  ("Used by: qbittorrent, telegram").
- Its Remove button is disabled, with that reason.
- Packages with `install_reason = dependency` show "Installed for other
  apps".

**`kpac` CLI:** `kpac install <name>`, `kpac remove <name>` and
`kpac update [name]` do the same, using the same functions as the App
Store (put the shared code in libkpac, not in either program).

- `kpac install ./file.kpac` (a local file) still works. Its requires are
  solved against installed + base + the catalog, and the missing pieces are
  downloaded.
- `kpac plan install <name>` prints the plan and changes nothing.

## Part G: test packages

Phase 3 makes the real library packages. Phase 2 needs small stand-ins:

- `kpac-test-libhello1`: provides `so:libkhello.so.1`, ships
  `/usr/lib/kanso/apps/libkhello.so.1`. Use a path that today's
  `program_path_ok()` already allows. The real library folder comes in
  phase 3.
- `kpac-test-hello`: a CLI program that links to `libkhello.so.1` and
  requires `so:libkhello.so.1`.
- `kpac-test-hello2`: also requires it.
- `kpac-test-conflict`: conflicts with `kpac-test-hello`.

Build them with the phase 1 producers. **They must be signed by the
owner** (the helper only trusts the release key; do not add a test key
to the helper or the image). Give the owner the four unsigned files and
wait. While you wait, the solver tests (Part H, first point) run without
signatures.

The owner publishes them in a separate test channel, not 2026.4, so
users never see them. Ask Gemini for that channel, `os_version=test`.
The App Store and `kpac` read the channel from
`/etc/kanso/depot-channel` when that file exists. Only root can write
it, because it is under `/etc`. It is never in a shipped image: add it to
the `kanso-release-check.sh` list from the anyboot brief, if that has
landed.

## Part H: phase 2 checks, in the dev VM

The dev VM is `~/kanso-vm/kanso-dev.img`, SSH on port 2223. Push with
`scripts/kanso-dev.sh`. It copies files as root; never copy into the
guest any other way. Show each step with a screenshot.

1. `ctest` for libkpac solv: plans for install with dependencies,
   remove with orphans, update, conflict, a missing require, a cycle, and
   the install order. No network, no signatures.
2. Helper rollback test: a transaction of four packages where the third
   fails activation. After it, the installed set and the disk are exactly
   as before.
3. With the owner-signed test packages, on the test channel:
   - Install `kpac-test-hello` from the App Store. The plan shows
     `kpac-test-libhello1`. After install, `hello` runs in Terminal, and
     the library shows "Installed for other apps" and "Used by:
     kpac-test-hello".
   - Install `kpac-test-hello2`. The library is not installed again.
   - Remove `kpac-test-hello`. The library stays: hello2 needs it.
   - Remove `kpac-test-hello2`. The library is removed in the same step.
   - Install `kpac-test-conflict` while hello is installed. The plan
     states the conflict, and nothing changes.
   - The same four steps again with `kpac` in Terminal.
4. A tampered catalog: point the cached catalog at a wrong sha256 for
   one test package. The App Store stops before the helper, and nothing
   changes.
5. Everything published today (2026.4) still installs and removes as
   before. Install and remove Ardour and one CLI tool.
6. `find / -xdev -uid 1000` outside `/users`, `/data`, `/home` and
   `/tmp` prints nothing afterwards.

## Phase 2: do not

- Do not trust the catalog for anything the helper decides.
- Do not add a signing key, and do not skip signature checks for tests.
  Never touch the owner's private key or passphrase.
- Do not install to new folders. That is phase 3.
- Do not upload a GitHub release image.

## Rules

- The App Store layout lane (`GROK_APP_STORE_LAYOUT.md`) is editing
  `DepotWindow.cpp`. Commit that work before phase 2 touches the App Store.

Work on main. Commit as Ailang-author, bob@pop-os.lan, with no AI trailer,
and stage named files only. One function per operation; files around 2000
lines.
