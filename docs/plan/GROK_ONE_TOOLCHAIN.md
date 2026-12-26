# Brief for Grok: one compiler, GCC 13, for 2027

From the owner: "pick one and stick with it", and "we stick with the
compiler version for the whole year". Kanso moves from GCC 12.3 to
buildroot's GCC 13.2. The image, the SDK, kanso-gcc and every package are
built with GCC 13. The rule is in CLAUDE.md (Fixed architectural
decisions).

## Why

Store apps, Qt 6.10.3 and LibreOffice were built with the host's
`/usr/bin/c++` (Ubuntu GCC 13.3). They need `GLIBCXX_3.4.32`. The R3 image
ships GCC 12.3's libstdc++, which stops at `GLIBCXX_3.4.30`. On the mule:

```
/usr/lib/kanso/apps/Colors.so: /usr/lib64/libstdc++.so.6:
  version `GLIBCXX_3.4.32' not found
```

GCC 13.2's libstdc++ provides `GLIBCXX_3.4.32`. With the new base, these
apps load as published, with no rebuild: alivejournal autoraise
bdirectconnect belife bookmarkconverter brie colors cortex devices filwip
functionplotter globe haikuwebsearch hdialog jammin kanso2048
lockworkstation lockworkstationpreflet niue randomizer rawaes rcclient
rcserver rename systeminfo.

`gcc14-runtime` was a workaround; its libstdc++ (`.so.6.0.35`) is GCC 16's,
from the host's Ubuntu PPA. It goes away.

## Now

1. **Get off `~/kanso-br`.** Stop any VM that runs from its images and any
   build that uses it. Claude rebuilds it in place with GCC 13.2. The owner
   will say when it is done. Do not make a second output folder: the disk
   is full.
2. **Pull origin main.** Your local main diverges from origin. The
   defconfig (`BR2_GCC_VERSION_13_X=y`), the kanso-gcc 13.2.0 hash and the
   signing check are there.

## After the rebuild

3. **Retire `gcc14-runtime`.** Drop it from the repack set and from every
   `requires`, and drop the `/usr/lib/kanso/lib/gcc14-runtime` RUNPATH
   entries. DRUMku and NAMku lose their private libstdc++.
4. **Build with the SDK toolchain** (`App-Store-Scripts-Tools-Packager/kpac-port.sh` sets `CC`/`CXX`
   to `~/kanso-br/host/bin/x86_64-buildroot-linux-gnu-*`). No bundled or
   packaged libstdc++/libgcc_s.
5. **Qt.** `~/kanso-qt/build-qtbase` used `/usr/bin/c++`. Use the buildroot
   g++ for the next qtbase and qhaiku build. The rest of GROK_QT_RUNTIME.md
   stands.
6. **Iceweasel (on the PC).** Build it with GCC 13 (the SDK), not clang, or
   signing refuses it. Hand the unsigned .kpac to the owner.

## What signing checks

The owner signs with `App-Store-Scripts-Tools-Packager/kpac-sign.sh`; `kpac-publish.sh` signs
through it. Each unsigned package is unpacked on /dev/shm and checked with
`App-Store-Scripts-Tools-Packager/kpac-self-contained.py --check`. If any package fails, none is
signed. The check reports:

- `compiler`: an ELF built by clang or by a GCC major version other than
  the toolchain's (13). Ubuntu GCC 13.3 passes; GCC 12 and 14 do not.
- `version`: an ELF that needs a symbol version the base lacks.
- `escapes`: a RUNPATH outside the package.
- `unreached`: a package library the file's RUNPATH does not reach.
- `missing`: a NEEDED library that nothing provides.

Run it on your stage before you pack. Exit 0 is the bar:

```
python3 -I App-Store-Scripts-Tools-Packager/kpac-self-contained.py STAGE --check
```

Without `--check`, the same script sets each ELF's RUNPATH to `$ORIGIN`
plus the package folders that hold its libraries.

## Rules that stand

- Don't sign or publish. Don't touch `~/kanso-keys`.
- Don't run `kpac-publish.sh` on the repack set.
- Prove each app on a running guest (it launches, the window shows) before
  you report it.
- Commit as Ailang-author and stage named files only. No force-push.
- No new folders for copies of images, stages or outputs. Delete what you
  stage once it is packed.

## Report

Write `docs/plan/TOOLCHAIN_REBUILD_REPORT.md`. Include one line per rebuilt
package: name, new version, `--check` exit code, and the guest launch
result. List anything that does not build with GCC 13.2, with the error.
