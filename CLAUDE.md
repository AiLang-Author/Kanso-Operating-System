# Kanso OS — Agent Guide

## What is this

Kanso OS is a Linux-native operating system. The product name is Kanso.
It keeps the Kanso application kits and stays out of the way. The kernel is
unmodified Linux. The libc is glibc. Binaries are standard ELF x86-64.

User-visible strings name the system Kanso. The Deskbar menu button is the "Start" oval.
The Kanso wordmark is allowed: the About box art
(`src/kanso/apps/aboutsystem/kanso_logo*.png`) and the sign-in screen use it.
Do not put the leaf, Walter, or "this system is Kanso" back into the UI.
Copyright lines that name Haiku, Inc. stay. App signatures
(`application/x-vnd.Kanso-*`), `__KANSO__`, `libbe`, and the `user.kanso.`
attribute prefix stay. Kanso is based on Haiku and is not the official Haiku
distribution. https://haiku-os.org

## Repository layout

```
src/
  haiku-upstream/   # READ-ONLY git submodule — Kanso source reference
  linux-upstream/   # READ-ONLY git submodule — Linux kernel headers reference
  kanso/            # ALL new/ported code goes here
    kits/           # Ported Kanso kits (app, interface, storage, support, etc.)
    servers/        # Ported system servers (app_server, registrar, input_server)
    apps/           # Ported apps (Tracker, Deskbar, Terminal)
    libs/           # Shared libraries (libkanso, compat headers)
    init/           # AOS Init (AILang PID 1 + ServiceDaemon)
    tools/          # Build tools, test harnesses
docs/
  plan/             # MASTER_PLAN.md, task graph, agent JSONs, manifests
  analysis/         # Kanso dependency analysis reports
  bridge-archive/   # Historical docs from the prototype phase
scripts/            # Build automation, CI helpers
config/             # Buildroot defconfig, CMake toolchain files
```

## Rules

### DEV MODE bypasses FileTree
`kanso.dev` on the kernel command line (passed only by the QEMU dev loop's
`run-qemu.sh`), or `kanso-dev on` (the admin account's password; root's
marker `/data/kanso/dev/<name>` until `kanso-dev off`), makes
`kanso-home-setup` link agent state (`.claude`,
`.grok`, `.local/bin`, ...) from `/users/<name>` into ext4
`/data/users/<name>`. Those links bypass FileTree's gate, catalog and row
security. Never make a shipped boot pass `kanso.dev`, and never build on
those links as if they were FileTree. See `docs/plan/FILETREE_KERNEL_VIEW.md`.

### Never modify the submodules
`src/haiku-upstream/` and `src/linux-upstream/` are read-only references.
Never commit changes inside them. Read from them, write to `src/kanso/`.

### Fixed architectural decisions — do not revisit
- Linux kernel, not Kanso kernel
- glibc, not musl, not libroot
- One compiler version: GCC 13 for 2027. Buildroot's GCC 13.2
  (`~/kanso-br/host/bin/x86_64-buildroot-linux-gnu-*`, the same compiler the
  SDK and kanso-gcc ship) builds the image and every package. Never ship a
  second libstdc++ or libgcc_s. `App-Store-Scripts-Tools-Packager/kpac-sign.sh` in the Kanso App Store repository refuses to sign an
  ELF from clang or any other GCC major version. Changing the version means
  rebuilding the image, the SDK and every package together
- Native ELF, standard dynamic linker
- x86-64 only (ARM64 is deferred, out of scope)
- Linux syscalls for the performance spine (see below), glibc for everything else
- CMake replaces Jam (all Jamfiles deleted)
- xattr replaces typed filesystem attributes
- inotify replaces node monitoring
- AOS Init (AILang PID 1) — not systemd, not OpenRC
- User accounts come from the Linux user database via glibc/NSS. Kanso's
  registrar authentication server is not ported
- Shutdown/reboot: registrar quits apps, AOS Init powers off (no `_kern_shutdown`)
- Timezone/RTC: a privileged helper for the time preferences app, not libkanso

### Linux syscall strategy — prefer direct syscalls over POSIX wrappers

Use Linux syscalls directly for the performance-critical substrate.
Use glibc normally for file I/O, networking, strings, math — no need to go raw there.

The goal is not to emulate Kanso's kernel API. It is to map each Kanso
primitive to the best Linux mechanism, which is often a syscall that has
no POSIX wrapper.

| Kanso primitive | Linux replacement | Why not POSIX |
|-----------------|-------------------|---------------|
| Ports (IPC) | `io_uring` SQ/CQ or `eventfd` + `epoll` | Socket sendmsg/recvmsg adds copies and context switches; io_uring batches submissions |
| Semaphores | `futex` (FUTEX_WAIT/WAKE/WAIT_BITSET) | pthread mutex+condvar is two kernel objects and can't do timed acquire with the same semantics |
| Areas (shared mem) | `memfd_create` + `mmap` + `process_vm_readv` | shm_open needs a filesystem path and cleanup; memfd is anonymous and fd-passable via SCM_RIGHTS |
| Threads | `pthread_create` + futex start gate, `gettid`, `tgkill`, `prctl(PR_SET_NAME)` | **Exception: never raw `clone3` for threads.** glibc must create every thread itself or TLS (`errno`), malloc arenas and stack guards break. Syscalls go around the thread, not into creating it |
| Teams | `posix_spawn`/`fork` + `pidfd_open`, `pidfd_send_signal`, `waitid(P_PIDFD)` | Raceless process management; no PID reuse bugs |
| wait_for_objects | `epoll_create1` + `eventfd` | Maps almost 1:1 to Kanso's wait model |
| Time | `clock_gettime` (vDSO, no syscall) | This one IS the POSIX call — it's already optimal |
| Sleep | `clock_nanosleep` | Same — POSIX is fine here |
| Node monitoring | `inotify_init1` + `inotify_add_watch` | Direct replacement, well-supported |
| Filesystem attrs | `fsetxattr` / `fgetxattr` / `flistxattr` | Direct replacement for Kanso's typed attributes |

Stubs in `OS.h` and `syscalls.h` become a thin translation layer to the
appropriate Linux syscall, not a recreation of Kanso's kernel semantics.
See `docs/plan/STUB_AUDIT.md` for the full mapping.

### Display and input — app_server owns the glass
Kanso talks to the kernel's display and input interfaces directly from C/C++.
No X11, no Wayland compositor, no udev, no libinput daemon. app_server (display)
and input_server (input) own these device nodes exclusively.

**Bring-up path: fbdev + evdev.** These are the simplest kernel-to-userspace
interfaces, and they are enough to get a usable desktop. Get pixels and input
working here first.

Display, fbdev (`/dev/fb0`):
- `open` + `ioctl(FBIOGET_VSCREENINFO / FBIOGET_FSCREENINFO)` for resolution,
  stride (`line_length`), bpp and the RGB channel layout
- `FBIOPUT_VSCREENINFO` to ask for 32 bpp; if the driver refuses, convert formats
  in the blit path and don't assume BGRA
- `mmap` the framebuffer; app_server draws into a back buffer in RAM and copies
  the damaged region to it
- Console: `ioctl(KDSETMODE, KD_GRAPHICS)` on the VT so the kernel console stops
  drawing over us. Restore `KD_TEXT` on exit and on crash

Input, evdev (`/dev/input/event*`):
- `open(O_RDONLY|O_NONBLOCK)` each node; `EVIOCGBIT` to tell keyboards from pointers
- `EVIOCGRAB` so keystrokes don't also reach the VT
- `read` `struct input_event`; map `EV_KEY` to Kanso key codes and `EV_REL`/`EV_ABS`
  to mouse moves, batched on `SYN_REPORT`
- Hotplug: inotify on `/dev/input` (devtmpfs makes the nodes; we run no udev)
- Feed everything into input_server's `epoll` loop

**Later: DRM/KMS** (`/dev/dri/card0`) replaces fbdev for mode switching, page
flip/vsync, multiple monitors and a hardware cursor plane. Hide the backend behind
one small display interface in app_server so fbdev and KMS can be swapped.

Design reference only (AILang code, not reused): the AILang OS display server
already runs on real hardware with fbdev + evdev. See
`~/Ailang-Self-Hosting-/Librarys/Display/System/Library.SysDisplay.ailang` and
`~/Ailang-OS/docs/aos/DEVICE_INTERFACES.md`. Known gaps there are worth avoiding:
it never switches to 32 bpp, and it assumes BGRA.

### How to pick up a task
1. Read `docs/plan/MASTER_PLAN.md` for the milestone and task table
2. Check the task's prerequisites — don't start until they're done
3. Read the agent JSON in `docs/plan/agents/` for full task details
4. Read the relevant Kanso source in `src/haiku-upstream/`
5. Write your replacement in the matching path under `src/kanso/`
6. Verify against the task's acceptance criteria before marking done

### Code conventions
- C++17 for all kit/server/app code
- Linux syscalls for the substrate, glibc for everything else
- `#include` paths: `<kanso/kits/app/BLooper.h>` not Kanso-style `<app/Looper.h>`
- Use glibc headers directly — no libroot shims
- Error codes: map Kanso status_t to errno where needed; see RT-013
- Threading: `pthread_create`/`pthread_exit`/`pthread_join` for lifecycle (never raw `clone3`), futex for synchronization
- Errors: POSIX-equivalent status codes are `-errno`. Return `B_FROM_POSIX_ERROR(errno)`, never bare `errno`. See RT-013 in `Errors.h`
- IPC: `io_uring` or `eventfd`+`epoll`; no port_id anywhere
- Shared memory: `memfd_create` + `mmap`; no area_id anywhere
- Semaphores: `futex` directly; no Kanso sem API anywhere

### No shoehorning: port to Linux, don't fake Kanso or BSD
When Kanso code doesn't fit Linux, change the code to use the native Linux API.
Don't make Linux look like Kanso (or BSD) so the old code compiles unchanged.
- **Never**: a header that shadows a glibc/kernel header (same relative path,
  e.g. `dirent.h`, `sys/types.h`); a `#define` or typedef of a name glibc or the
  kernel owns (`E*`, `O_*`, `SIOC*`, `AF_*`, `dev_t` ...); copied BSD headers
  (`net/if_dl.h`, `net/if_media.h`, `sys/sockio.h` ...); code kept behind
  `#ifdef __KANSO__` or a `KANSO-TODO` instead of ported; stubs that return
  success without doing the work.
- Kanso does **not** define `__KANSO__`. Resolve each Kanso platform guard by
  keeping exactly one code path.
- Allowed: Kanso's public API implemented on Linux (that's the product), and
  boundary conversions where a Kanso format meets a Linux one (wire formats,
  on-disk attribute encoding), in one named `*compat*` file.
- Every shim that exists anyway is listed in `docs/plan/SHIM_REGISTER.md` with
  its exit plan. `scripts/shim_audit.sh` must report 0 unregistered findings; a
  new finding without a register entry doesn't land. Removing a shim means
  deleting its register row in the same commit.

### Build system
CMake 3.20+. The top-level CMakeLists.txt defines the project.
Each kit/server/app has its own CMakeLists.txt under `src/kanso/`.
Build with:
```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

### Testing
Write tests alongside the code. Test files go next to the source:
`src/kanso/kits/app/tests/BLooperTest.cpp`. Use Google Test.
Run tests with `ctest --test-dir build`.

### Commit style
Short imperative subject line. Reference the task ID:
```
IPC-001: implement socket-based BLooper message dispatch
```

## Agent roles

| Agent | Scope |
|-------|-------|
| runtime | libroot replacement, POSIX compat headers, type defs |
| transform | Mechanical API replacements (sed, AST transforms) |
| ipc | BLooper/BMessage/BMessenger socket implementation |
| graphics | app_server, framebuffer, input, Interface Kit |
| init | AOS Init, ServiceDaemon, launch infrastructure |
| filesystem | xattr, inotify, MIME, BVolume, BQuery |
| build | CMake, Buildroot, packaging, CI |

## Critical path

IPC-001 (socket-based BLooper) is the single biggest bottleneck —
it blocks 7 milestones. Prioritize it above all else.

## Key files for reference

- `scripts/link_probe.sh` — progress measure: undefined symbols per lane when all
  archives + libkanso link with `-z defs`. Never raise `docs/plan/link_baseline.txt`
- `src/kanso/libs/libkanso/` — libroot replacement; one subdirectory per lane
- `docs/plan/IPC_TRANSPORT.md` — ports/messaging/cross-process memory design.
  Read it before touching ports, areas, BMessenger or ServerLink
- `scripts/shim_audit.sh` + `docs/plan/SHIM_REGISTER.md` — every compatibility shim,
  why it exists and how it goes away; the audit fails on unregistered shims
- `scripts/README.md` — which build script to use when. Every image tested for a
  release or published comes from `scripts/kanso-release.sh <name>`, never from
  `~/kanso-br/images/` (`BUILD_ID=dev` in `/etc/os-release`, SSH key inside)
- `scripts/kanso-buildroot.sh`, `config/buildroot/` — QEMU dev image (br2-external);
  boot with `config/buildroot/board/kanso/qemu-x86_64/run-qemu.sh`, SSH on port 2223.
  Rebuild the image only when the base system changes (packages, kernel, defconfig,
  overlay, fonts)
- `scripts/kanso-dev.sh` — the edit/run loop: cross-builds Kanso with buildroot's
  toolchain into `build-guest/`, pushes only changed files into the running guest
  over SSH, restarts the changed programs. Seconds, no image rebuild.
  `--src ~/kanso-wt/<LANE>` for a lane worktree, `--port N` for another guest.
  `scripts/kanso-stage.sh` is the guest file layout, shared with `kanso.mk`
- `scripts/kanso-app-smoke.sh` — launches GUI apps in a running guest, reports
  OK / NOWIN / EXIT / CRASH per app with a screenshot. The bar for a ported app
- `scripts/kanso-bootattrs.sh` (guest: `/usr/lib/kanso/kanso-bootattrs`) — builds
  the MIME database at boot from Kanso's compiled type definitions
  (`src/kanso/data/mime_db`) with `resattr` and `mimeset`, writes the Deskbar
  directory attributes (`src/kanso/data/directory_attrs`) the same way, and
  applies `src/kanso/data/default-apps` where `META:PREF_APP` is empty or a
  placeholder. AOS Init runs it before kanso-svc. Both are xattrs, which the
  image build can't carry. The rootfs needs ext4 `ea_inode` for attributes
  over 4 KB (big icons)
- `docs/plan/MASTER_PLAN.md` — full plan with all 84 tasks
- `docs/plan/TASK_GRAPH.json` — machine-readable task graph
- `docs/plan/DEPENDENCY_GRAPH.json` — dependency edges
- `docs/plan/agents/agent*_*.json` — per-agent task details
