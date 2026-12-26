# Dependencies phase 1 report

Checked 2026-12-20 against the 142 packages on channel 2026.4/x86_64.

## Base image

`write-base-provides.sh` runs after `check-system-owner.sh`. It reads `VERSION_ID` from the image `/usr/lib/os-release` and every `DT_SONAME` under `/lib`, `/lib64`, `/usr/lib` (not `/usr/lib/kanso/apps`), and `/usr/local/qt6/lib` when that directory exists. The cross `readelf` is used. The same text is written to `images/base-provides-2026.4.txt`.

The file has 236 lines, is sorted in byte order, and starts with `kanso_base = 2026.4`. It contains `so:libc.so.6`, `so:libstdc++.so.6`, and `so:libpq.so.5`. The running image tree has no `/usr/local/qt6`, so Qt is not in the base list.

`make rootfs-ext2` started a kernel rebuild: syncconfig re-merged `linux.fragment` and the kernel config changed. That rebuild was stopped so `images/bzImage` stayed the existing build. The generated file was then written into the existing `images/rootfs.ext2` at `/usr/share/kanso/base-provides` (mode 0644, root). The next image build runs the hook itself.

## What a package records

The container requires an operator and a version on every resolvable, and a version must start with a digit. A SONAME has no version of its own. A public library is recorded as `provides so:<SONAME> = 0`. The SONAME is the identity. `0` means that.

Phase 1 does not add `requires so:` lines. Libraries in the base list are dropped. Libraries the package carries (a `DT_SONAME`, or a file or symlink of that name) stay private and are not requirements. A name that is in neither place is an error: the package would not run. Packages still carry their own copies. Today's install helper still accepts only `requires kanso_base`, so a recorded `so:` requirement would make the install fail. That refusal is unchanged.

A library is public only when its path is public. Anything under `usr/lib/kanso`, a `--private-dir`, or a `lib/` directory that is not `lib`, `usr/lib`, `lib64`, or `usr/lib64` is private.

## Producers

All of these call `App-Store-Scripts-Tools-Packager/kpac-deps.sh`. The logic is not copied.

- `App-Store-Scripts-Tools-Packager/kpac-port.sh` (`--private-dir usr/lib`)
- `cmake/KansoPackage.cmake`, inside `kanso_package_build`. `kanso_package_program` uses that function. App modules land in `usr/lib/kanso/apps`, which is private.
- Kanso-Ports `media-sound/ardour/pack-kpac.sh`
- Kanso-Ports `app-office/libreoffice/kanso/pack-kpac.sh`
- Kanso-Ports `net-im/telegram-desktop/kanso/pack-kpac.sh`
- Kanso-Ports `src/kanso/apps/namp/pack-kpac.sh`
- Kanso-Ports `src/kanso/apps/drumku/pack-kpac.sh`
- Kanso-Ports `src/kanso/apps/rktuner/pack-kpac.sh`

Iceweasel and Mail Hound have no pack script. `scripts/kanso-stage.sh` copies their trees into the image. The repack below ran the shared tool with `--private-dir usr/lib/iceweasel` and `--private-dir usr/lib/mailhound`. Kasen and Namku have no pack script in the tree; their libraries live under `usr/lib/kanso`, which the tool treats as private.

## Check over the published set

Unsigned repacks are in `/home/bob/kanso-kpac-out/deps-phase1` (142 files). Nothing there is signed. `kpac-deps-check.sh` exited 0.

- unprovided requires: none
- `so:` names provided by two packages: none
- no package in this set gained a `provides so:` line. Every shipped library is under a private path. `kpac info` on Ardour, Iceweasel, and 7zip (a `kpac-port.sh` package) still shows `requires kanso_base >= 2026.4` and the package's own provide.

`kpac info` on a package that installs a public shared object prints `provides so:<SONAME> = 0`. A throwaway stage with `libz` in `lib/` produced `provides so:libz.so.1 = 0`.

Duplicate library files (bytes are the sum of the copies):

| bytes | copies | file |
| --- | --- | --- |
| 364124320 | 2 | libxul.so |
| 61590784 | 2 | libicudata.so.74 |
| 22478208 | 2 | libQt6Gui.so.6.10.3 |
| 21102080 | 2 | libonnxruntime.so |
| 19882384 | 2 | libQt6Widgets.so.6.10.3 |
| 18486480 | 2 | libgkcodecs.so |
| 17181792 | 2 | libQt6Core.so.6.10.3 |
| 14743928 | 5 | libstdc++.so.6 |
| 8208864 | 2 | libmozavcodec.so |
| 6910608 | 2 | libicui18n.so.74 |

66 filenames are copied into more than one package. Their bytes add up to 608662368. `libxul.so` is the largest single file: Iceweasel and Mail Hound. The Qt libraries are the next group: LibreOffice and Telegram carry `libQt6Gui`, `libQt6Widgets`, `libQt6Core`, and `libQt6DBus`. Those four files add up to 61947472 bytes. Phase 3's saving on Qt is that group, not one file larger than libxul.

## Tests

`ctest -R '^(depot_catalog|kpac_activate_helper)$'` passed. Those are the packaging tests in this tree. Phase 1 does not change libkpac.

The dev VM install of three repacked packages is waiting on signatures. The helper rejects an unsigned archive, and phase 1 does not touch the key. Three small unsigned files:

```
kpac sign --key ~/kanso-keys/kanso-packages-2026.key \
  /home/bob/kanso-kpac-out/deps-phase1/abook-1.0.0-x86_64.kpac \
  /home/bob/kanso-kpac-out/deps-phase1/beohms-1.0.0-x86_64.kpac \
  /home/bob/kanso-kpac-out/deps-phase1/btop-1.4.8-x86_64.kpac
```
