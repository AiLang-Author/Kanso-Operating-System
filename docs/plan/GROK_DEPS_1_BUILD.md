# Grok brief: packages record their real dependencies (dependencies phase 1)

Read `docs/plan/PACKAGE_DEPENDENCIES_STUDY.md` first. The owner decided:

- Libraries install side by side by ABI major.
- Qt is split into modules.
- Orphaned libraries are removed automatically.

This brief is phase 1, and **only the build side changes**. No change to
kpac activation, the App Store, jaild, or anything that runs on a user's
machine. Phase 2 (the resolver) and phase 3 (the `lib` kind and Qt) are
later briefs.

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

- `scripts/kpac-port.sh`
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

Put the generation in one shared tool, `scripts/kpac-deps.sh` (or a
small C++ tool next to `kpac` if a shell script gets slow on LibreOffice),
used by every producer. Do not keep a copy of the logic in each.

## Part C: a check over a whole set of packages

`scripts/kpac-deps-check.sh <base-provides> <dir of .kpac>`:

- Loads every package's provides and requires from `kpac info`.
- Prints each require that neither base nor another package in the set
  provides, and exits nonzero if there is one.
- Prints each `so:` name that two packages both provide. That is allowed,
  but list it, because phase 3 has to choose between them.
- Prints a size table: for each library bundled in more than one package,
  how many copies there are and their total size. This is the number that
  says what phase 3 saves. Qt is expected at the top.

## Checks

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

## Do not

- Do not publish the repacked packages to kansoos.com. Give the owner the
  directory. The owner signs and publishes with the private key. Never
  touch the key or its passphrase.
- Do not change activation, the App Store, `kpac install`, jaild or
  `program_path_ok()`.
- Do not stop bundling libraries. That is phase 3, after the owner decides
  whether existing ports keep their bundles.
- Do not add `ld.so.conf` entries or `LD_LIBRARY_PATH`.
- Do not upload a GitHub release image. The owner is holding it.

## Rules

Work on main. Commit as Ailang-author, bob@pop-os.lan, with no AI trailer,
and stage named files only. One function per operation; files around 2000
lines.
