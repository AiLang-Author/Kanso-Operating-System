# Grok brief: repack fixes, round 2

Round 1 (`GROK_REPACK_FIXES.md`, A to D) is in the dev VM on channel
`test`, signed. Ardour, DRUMku, NAMku and Kasen start. Activation now
refuses unplaced files, and Telegram and LibreOffice install under
`/usr/lib/kanso/`. Four faults remain. E and F are packaging. G and H
are code in Kanso-Ports. One commit each.

## E. LibreOffice needs a newer C++ runtime

`/usr/bin/LibreOffice` exits at once:

```
soffice.bin: /usr/lib64/libstdc++.so.6: version `GLIBCXX_3.4.32' not found
  (required by .../program/libdrawinglayerlo.so)
... GLIBCXX_3.4.31 ... (libsaxlo.so, libdbtoolslo.so, ...)
```

The base image's `libstdc++.so.6.0.30` stops at `GLIBCXX_3.4.30` (GCC 12).
DRUMku and NAMku carry a private `libstdc++.so.6` in their own folder;
LibreOffice carries none.

- Make one library package holding the GCC runtime the ports were built
  with: `libstdc++.so.6` and `libgcc_s.so.1`, under
  `/usr/lib/kanso/lib/<name>/lib`. Name it by the GCC major, for example
  `gcc14-runtime`, so a later GCC can sit beside it.
- LibreOffice requires it. Every ELF in the package, `soffice.bin` and
  `program/*.so` included, gets that folder in RUNPATH after its own
  folders. The first `libstdc++.so.6` the loader finds is the one every
  later library shares, so it has to be on the path of the executable
  itself.
- DRUMku and NAMku keep their private copies this round; they work.
  Record in the report that they move to the runtime package later.
- Revision `24.8.7.2-3`.

Do not upgrade the base image's libstdc++. No image builds until the
owner says so.

## F. The NEEDED check also checks symbol versions

`App-Store-Scripts-Tools-Packager/kpac-needed-check.sh` reported LibreOffice as resolved. It checks
that each `NEEDED` soname is found, not that the library found defines
the versions the ELF asks for. Add that:

- For each ELF, read its version needs (`readelf -V`, "Version needs":
  file plus version names such as `GLIBCXX_3.4.32`, `GLIBC_2.38`,
  `Qt_6.10`).
- Find the library that file resolves to, by the same search the check
  already does, and read its version definitions.
- A missing version is a failure, printed as
  `<package> <elf>: <lib> lacks <version>`.
- For base-system libraries, use the image's target tree the check
  already uses for base sonames.

Run it over the 176-package set and the round-2 archives. List every
failure in the report, not only LibreOffice's.

## G. Ardour hangs on quit (Kanso-Ports `kanso_x11`)

To reproduce: start Ardour, then quit it. The windows close, but the
process stays and Deskbar keeps its entry. Stacks taken from the hung
process in the dev VM:

- Main thread: `ARDOUR::cleanup()` → `vstfx_exit()` → futex wait. That is
  `pthread_join` on the LXVST event-loop thread.
- `LXVSTEventLoop`: `XCloseDisplay` (`libX11.so.6` +0x3b599) → libbe
  lock → libkanso sem wait.
- `x11 app`: `kanso_x11_pump_app` → `BApplication::Run` → libbe lock
  → libkanso sem wait.

The cause is in `src/kanso/libs/kanso_x11/src/Shim.cpp`. `XOpenDisplay`
returns the one shared `gDisplay` to every caller, and Ardour's GUI and
its LXVST event loop each open a display. The first `XCloseDisplay`
(the LXVST thread's, at quit) tears the shared display down for
everyone. It locks and quits every window, posts `B_QUIT_REQUESTED` to
the application and waits for the pump thread, while the other users
still hold it.

- Count the opens. `XCloseDisplay` drops one reference, and only the
  last one does the teardown.
- The teardown must not wait on a looper that needs a lock held by the
  thread doing the teardown. Check the order: window `Lock()`/`Quit()`,
  then `PostMessage(B_QUIT_REQUESTED)`, then `wait_for_thread(pump)`.
- Add a test in kanso_x11's tests: open the display twice, close it
  from a second thread while the first still has a window, and require
  both closes to return.
- Rebuild Ardour as `9.11.0-3`. Then start it in the dev VM, quit it,
  and confirm the process exits.

## H. Telegram crashes on its first start (qt6-base `qhaiku` OpenGL)

The first start dies right after Qt makes an OpenGL context:

```
qt.qpa.openglcontext: Created 0x556a8cf52110 based on requested QSurfaceFormat(version 2.1 ...)
Telegram[13724]: segfault at 556a8bf3df30 ip 0000556a8bf3df30 ... error 15
```

`ip` equals the fault address, and both are on the heap, so the program
called a function pointer that points into data. The likely source is
the `qhaiku` platform plugin in the `qt6-base` package: it hands out a GL
context whose `getProcAddress` or function table is not real. Telegram
records the crash and turns OpenGL off on its next start, so it runs the
second time, with a "Keep Disabled / Enable" box.

- Find what `qhaiku` returns for OpenGL (context creation and
  `getProcAddress`).
- If Kanso has no working GL path for Qt, the plugin must say so:
  `hasCapability(OpenGL)` false and no context, so Qt programs fall
  back to raster from the first start. Do not hand out a context that
  crashes.
- Rebuild `qt6-base` as a new revision, and Telegram only if it needs
  it. Check with a fresh Telegram profile, removing its working
  folder, that the first start shows the login window without the
  OpenGL box.

## Checks

1. `App-Store-Scripts-Tools-Packager/kpac-needed-check.sh` with F passes on the round-2 archives,
   and its failure list for the 176-package set is in the report.
2. `App-Store-Scripts-Tools-Packager/kpac-deps-check.sh` exits 0 on the full set.
3. The four kpac test programs and the kanso_x11 tests pass.
4. Add a section "Repack fixes, round 2" to `docs/plan/REPACKAGE_REPORT.md`.
   It names each archive to sign, with its sha256.

## Do not

- Sign or publish anything, run `App-Store-Scripts-Tools-Packager/kpac-publish.sh`, or touch
  channel 2026.4.
- Add `ld.so.conf` entries or `LD_LIBRARY_PATH`, or widen `program_path_ok`.
- Build or upload an image.
- Force-push.
