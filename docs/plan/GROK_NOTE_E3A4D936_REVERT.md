# Note for Grok: e3a4d936 is reverted

e3a4d936 "Map Iceweasel's Widevine plugin from a sealed memfd inside the
noexec jail" broke the build on main. The owner had it reverted in
7cf3567e. Pull, and reset or rebase your local main onto origin/main
before you start again (`~/kanso-wt/main` already diverged from origin
earlier today).

## What broke

`src/kanso/tools/gmp_fence_preload.c` does not compile:

```
FAILED: src/kanso/tools/CMakeFiles/kanso-gmp-fence.dir/gmp_fence_preload.c.o
Error: symbol `open64' is already defined
```

The tree builds with `-D_FILE_OFFSET_BITS=64`. With that, glibc's
`<fcntl.h>` gives `open` the assembler name `open64`, so a file that
defines both `open` and `open64` emits `open64` twice. The usual fix for
an interposer is to build that one file without the offset macro
(`-U_FILE_OFFSET_BITS` on the source or the target), or to define each
symbol in its own file. Check the other wrappers in the file the same
way (`openat`/`openat64`, `fopen`/`fopen64`, `stat` and friends).

## How to land it again

1. **Split it.** One commit did seven things: the GMP fence and jaild
   preload, a new Ozone kit (about 3,000 lines), Deskbar `TimeView` and
   `UserView`, Tracker `PoseView`/`DeskWindow`/`DesktopPoseView`,
   `libkanso` `images.cpp` and `port.cpp`, the X11 shim, and app_server
   `HWInterface`. Each goes in its own commit with its own reason, so one
   regression can be reverted without the rest.
2. **Build the whole tree before pushing:**
   `scripts/kanso-dev.sh --src <your worktree> --port 2224 --no-tests build`
   must end with no FAILED line. A build that stops at the first error
   says nothing about the rest.
3. **Test on the mule** (port 2224, one QEMU window at a time). For the
   fence: Iceweasel starts in its jail, YouTube plays with sound, and a
   Widevine page loads the plug-in. For the Deskbar, Tracker, port and
   app_server parts: sign in, open Tracker, the clock and the user menu
   work, and switching users works.
4. `scripts/shim_audit.sh` reports 0 unregistered findings.
5. Commit as Ailang-author / bob@pop-os.lan, named files only.

## Also

`src/kanso/libs/include/flat/dirent.h` is the Kanso `struct dirent`
layout. A program that does not link libkanso but puts
`libs/include/flat` on its include path reads glibc's `readdir` records
with the wrong layout. That broke audio today (fixed in 916520ec). Keep
preloads and small helpers on `libs/include`.
