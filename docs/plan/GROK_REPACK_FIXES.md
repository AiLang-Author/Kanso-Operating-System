# Repack fixes: Telegram, LibreOffice, DRUMku, NAMku, Ardour

The Part 5 checks (`docs/plan/REPACKAGE_REPORT.md`, 84f688c9) found
three packaging faults and one activation fault. The solver, the library
packages, update, and remove all work. Fix these, rebuild the affected
archives unsigned into `/home/bob/kanso-kpac-out/repack-2026.4/`, and
stop. The owner signs; Claude publishes to `test` and reruns the checks.

Commit as usual (`Ailang-author`, no trailer). OS changes go on main;
launcher changes go on Kanso-Ports master. Do one item per commit.

## A. Telegram and LibreOffice install no program

Their payload is in `usr/lib/telegram/` and `usr/lib/libreoffice/`.
`program_path_ok()` in `src/kanso/libs/libkpac/vfs/activate.cpp` admits
only `/usr/bin/`, `/usr/lib/kanso/`, `/usr/share/kanso/`,
`/usr/lib/iceweasel/` and `/usr/lib/mailhound/`. `stage_one()` skips
everything else and returns OK, so only `/usr/bin/Telegram` and
`/usr/bin/LibreOffice` land. Both exit: "No such file or directory".
The 2026.4 archives have the same layout.

Fix:

1. Move the payload to `usr/lib/kanso/telegram/` and
   `usr/lib/kanso/libreoffice/`, the way Ardour uses
   `usr/lib/kanso/ardour/`.
2. Change the launchers in Kanso-Ports to exec the new paths. Change any
   path baked into the payload too: RUNPATH entries that name
   `/usr/lib/telegram` or `/usr/lib/libreoffice`, LibreOffice's
   `program/` paths in `bootstraprc`, `fundamentalrc`, `sofficerc` and
   `unorc` if they are absolute, and `QT_PLUGIN_PATH` if it names the old
   folder.
3. Do not add `/usr/lib/telegram` or `/usr/lib/libreoffice` to the
   allowed list. Iceweasel and Mail Hound are the only exceptions and
   stay that way.
4. Bump both to `-2` (`7.1.3-2`, `24.8.7.2-2`).

## B. DRUMku and NAMku cannot find their own libstdc++

The repack set the program's RUNPATH to
`/usr/lib/kanso/lib/libsamplerate/lib` alone. The bundled
`libstdc++.so.6` and `libgcc_s.so.1` in `/usr/lib/kanso/drumku`
(`/usr/lib/kanso/namku`) are no longer searched, the base copy loads, and
the program exits: "GLIBCXX_3.4.32 not found".

Fix: RUNPATH is the private folder first, then the library packages:
`/usr/lib/kanso/drumku:/usr/lib/kanso/lib/libsamplerate/lib`. Check
every ELF in both archives, including the VST3 `.so` files, not only
`/usr/bin/*`. Check NAMP, Kasen and RKTuner the same way, even though
Kasen started. Bump to `-2`.

Fix the repack tool, not just these archives: when it rewrites RUNPATH,
it keeps every entry that points inside the package and appends the
library-package entries after them.

## C. Ardour: half the X11 family moved

Ardour's bundled cairo now finds libX11 in `libx11-6`, but it still loads
the bundled libXrender, and that copy does not match: "libcairo.so.2:
undefined symbol: XRenderCompositeText32". Ardour still bundles
libXrender, libXrandr, libXi, libXinerama, libXfixes, libXdamage,
libXcomposite and libxml2.

Fix, choose one and say which in the report:

- unbundle the whole X11 family Ardour uses (new `libxrender-1`,
  `libxrandr-2`, ... library packages, built from the same X.Org release
  as `libx11-6`); or
- keep libX11, libxcb, libXau, libXdmcp and libXext bundled in Ardour as
  well, so the X11 family inside Ardour is one set, and drop those
  requires from Ardour.

The first is the direction of the study; the second is acceptable for
Alpha1 if the first needs new library builds. Bump to `9.11.0-2`.

## D. Activation reports OK for a file it did not place

`stage_one()` returns `KPAC_OK` when `member_disk_ok()` refuses a file
member, so a package can install "successfully" with its program
missing. That is how A went unnoticed.

Fix in `activate.cpp`, before anything is written: a file or symlink
member of an `app` package that `member_disk_ok()` refuses fails the
activation with `KPAC_ERR_META` and a line in the helper log naming the
path. Directories are unaffected. `cli` packages keep their own path.
`kanso-sdk` keeps `sdk_file_ok()`. Add a case to
`src/kanso/libs/libkpac/tests/kpac_activate_tests.cpp`: an app package
with `usr/lib/elsewhere/prog` is refused and leaves nothing behind.

Before pushing D, scan every archive in
`/home/bob/kanso-kpac-out/deps-phase1/` and `repack-2026.4/` with the
same rule. Only Telegram and LibreOffice should fail, and after A
neither does. List the scan result in the report.

## Checks before handing back

On the host, for each changed archive:

- `kpac info --human` shows no member outside the allowed folders.
- For every ELF, each `NEEDED` resolves through its RUNPATH to a file in
  the same archive, a library package that it requires, or
  `base-provides`. Write this as a small script next to
  `kpac-deps-check.sh` if one does not exist, and run it on the whole set.
- `kpac-deps-check.sh` on the full set exits 0.
- `kpac-solv-tests`, `kpac-install-tests`, `kpac-transaction-tests`,
  `kpac-activate-tests` pass.

Then add a "Repack fixes" section to `REPACKAGE_REPORT.md`: what changed
per package, the RUNPATHs, the choice for C, the D scan result, and the
list of archives to sign.

## Do not

- Sign, publish, or run `App-Store-Scripts-Tools-Packager/kpac-publish.sh`.
- Add `ld.so.conf` entries or `LD_LIBRARY_PATH`.
- Widen `program_path_ok()`.
- Touch the 2026.4 channel.
