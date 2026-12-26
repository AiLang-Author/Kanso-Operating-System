# KPAC rebuild: INSTALL_RPATH fix for 133 app launchers

Commit `d8fe25c9` added `INSTALL_RPATH "/usr/lib/kanso/apps"` to
`cmake/KansoApps.cmake`. Before this fix, every cmake-built app
launcher in a kpac package had no RUNPATH, so `ld.so` could not find
the app's `.so` module at `/usr/lib/kanso/apps/<Name>.so`. The base
image was unaffected (Buildroot's fix-rpath sanitizer handled it),
but every kpac-installed app was broken.

## What to do

1. **Pull main.** The fix is at `d8fe25c9`.

2. **Rebuild the image.** A full `scripts/kanso-buildroot.sh` so the
   toolchain picks up the CMake change.

3. **Rebuild all cmake-built kpac app packages.** These are the 133
   packages whose launcher is built by `kanso_finish_ported_apps()`.
   The kpac-port packages (Telegram, LibreOffice, Ardour, DRUMku,
   NAMku, Kasen, etc.) are **not affected** — they use `patchelf`
   and already have correct RUNPATH. Skip them.

4. **Verify before signing.** Pick three rebuilt packages at random
   and check the launcher binary:
   ```sh
   readelf -d /path/to/staged/usr/bin/DeskCalc | grep RUNPATH
   ```
   Expected output:
   ```
   0x000000000000001d (RUNPATH)  Library runpath: [/usr/lib/kanso/apps]
   ```
   If any launcher shows no RUNPATH or an empty RUNPATH, stop and
   investigate.

5. **Place unsigned archives** in `/home/bob/kanso-kpac-out/rebuild-rpath/`.
   The owner signs. Do not sign them yourself.

6. **Do not publish.** The owner uploads to 2026.4 after signing.

## What not to do

- Do not touch the 21 kpac-port packages.
- Do not change any package version numbers. The content is the same;
  only the RUNPATH in the launcher binary changes.
- Do not modify `kanso-stage.sh`, `post-build.sh`, or the defconfig.
- Do not run `App-Store-Scripts-Tools-Packager/kpac-publish.sh`.

## Commit style

Commit as usual (`Ailang-author`, no trailer). No code changes are
needed — the CMake fix is already on main. This is a rebuild-and-
repackage task only.
