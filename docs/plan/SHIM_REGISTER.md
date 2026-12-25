# Shim register

Every compatibility shim in the tree, with the reason it exists and how it goes
away. `scripts/shim_audit.sh` finds shims mechanically and fails on any finding
whose file isn't listed here. The goal is zero shims. This file shrinks over time.

## What counts as a shim

| Kind | Example | Verdict |
|---|---|---|
| **Product**: Kanso public API implemented on Linux | `create_sem` on futex, `BMessenger` over sockets | Not a shim. That's Kanso. |
| **Port**: Kanso code changed to call Linux directly | `_kern_read_stat` → `fstatat` at the call site | The goal |
| **Boundary conversion**: one named place where a Kanso format meets a Linux one (wire format, on-disk attribute encoding) | `fs/compat_types.h` | Allowed, if it lives in a `*compat*` file and is listed here |
| **Shim**: makes Linux look like Kanso/BSD so unchanged code compiles | shadowing `<dirent.h>`, redefining `SIOC*`, typedef'ing `dev_t`, `#ifdef __KANSO__` dead bodies, fake success stubs | Must be listed here with an exit plan, then removed |

Never allowed, even temporarily: a header that **shadows a glibc or kernel
header** (same relative path, so `-I` order picks the struct layout); a
**redefinition of a number the kernel interprets** (ioctl requests, open flags,
errno, address families). Both compile cleanly and corrupt at runtime.

Kanso does not define `__KANSO__`. Code under `#ifdef __KANSO__` assumes the
Kanso kernel. Each such guard is resolved by keeping exactly one path.

## Open shims

| ID | Where | What | Why it exists | Exit plan | Owner |
|---|---|---|---|---|---|
| S-01 | `src/kanso/libs/include/kanso/posix/sys/types.h` (via `flat/sys/types.h`) | Shadows `<sys/types.h>`; `dev_t` int32, `ino_t` int64 | Kanso's 32-bit `dev_t` | Delete; native glibc types; conversions in `fs/compat_types.h` | L5 (G4) |
| S-02 | `src/kanso/libs/include/kanso/posix/dirent.h` (via `flat/dirent.h`) | Shadows `<dirent.h>` with Kanso's `struct dirent` (`d_dev`, `d_pdev`, `d_pino`). `-DMOZILLA_CLIENT` (Iceweasel) `include_next`s glibc and must not define `_DIRENT_H` | `BDirectory::GetNextDirents`/`_kern_read_dir` Kanso layout. Tracker still needs `d_pdev` and `d_pino` | Delete. Native glibc `dirent`; dev/parent come from the directory's `node_ref`. **Live bug:** `kits/locale/LocaleRosterData.cpp` calls glibc `readdir()` against the Kanso layout | L5 (G4) |
| S-03 | `src/kanso/libs/include/kanso/posix/compat/sys/stat.h` | `struct stat_beos` | BeOS binary-compat stat conversion | Delete with `convert_*_stat_beos` callers if they only serve BeOS binaries; else a boundary in `fs/compat_types.h` | L5 (G4) |
| S-04 | `src/kanso/libs/include/kanso/storage/Statable.h`, `src/kanso/libs/libkanso/fs/stat_beos.cpp` | `#define st_crtime` (`st_ctim.tv_sec` in the header, `__glibc_reserved[0]` in the converter), duplicate `S_IUMSK`, `O_NOTRAVERSE` | No creation time in `struct stat` | `statx(STATX_BTIME)`; delete the macros | L5 (G4) |
| S-05 | `src/kanso/libs/include/kanso/storage/StorageDefs.h` | `O_NOTRAVERSE` 0x2000 (a number the kernel interprets as something else), `O_RWMASK`, `S_IUMSK`, `SYMLOOP_MAX` | Kanso open flags | Call sites use `O_NOFOLLOW`; delete `O_NOTRAVERSE`. The others: use glibc's names where they exist, otherwise keep one Kanso API constant that doesn't collide | L5 (G4) |
| S-06 | `src/kanso/libs/include/kanso/drivers/fs_interface.h` | Flags-only stub of the Kanso kernel FS-module API | Kits include it for a few constants | Move the needed constants to their user, delete the header | L5 (G4) |
| S-11 | `src/kanso/libs/include/kanso/system/syscalls.h` | 48 Kanso `_kern_*` syscall declarations, implemented in libkanso | The kits call Kanso's syscall layer | Transitional boundary. TX-017 replaces each `_kern_*` call in the kits with the direct Linux call; delete declarations as their callers go; delete the header | L5, L6, then TX-017 |
| S-14 | `src/kanso/libs/libroot/stack_protector.cpp` | Defines `__stack_chk_fail`, `__stack_chk_fail_local`, `__stack_chk_guard` | Kanso's libroot provides stack protection itself | **Delete** (don't move it into libkanso): glibc provides these, and an override would replace glibc's stack-smashing protection | G1 (B0) |
| S-15 | `src/kanso/libs/include/kanso/net/NetworkInterface.h` | `#define IFF_LINK (1u << 16)` (Linux `IFF_LOWER_UP`) and `IFF_CONFIGURING (1u << 31)` (never set) | Kanso public flag names that NetworkStatus and the Network panel test against `BNetworkInterface::Flags()`, which returns Linux `ifi_flags`. Kanso's `IFF_LINK` value 0x1000 is Linux `IFF_MULTICAST`, so the Kanso number would be wrong | Callers ask `BNetworkInterface::HasLink()` (and drop the configuring state, which Linux does not report); delete both defines | G17 (APPS) |
| S-16 | `src/kanso/libs/include/kanso/opengl/GL/gl.h`, `src/kanso/libs/include/kanso/opengl/GL/glext.h` (via `flat/GL/`) | Shadow `<GL/gl.h>` and `<GL/glext.h>` with copies of Mesa 24.0.0's headers | Buildroot deletes `usr/include/GL` when GLX is off, so the sysroot has no GL headers for `BGLView` and the GL apps | Delete the copies. Keep Mesa's own headers in the sysroot (a post-build or package hook that installs `include/GL` without GLX), or move the copies under a Kanso-only path that cannot shadow a system `<GL/...>` | G28 (GL) |
| S-17 | `src/kanso/kits/media/pidfd_compat.h` | `extern "C"` around `<sys/pidfd.h>` | glibc 2.38 declares `pidfd_open` and `pidfd_send_signal` without `__BEGIN_DECLS`, so a C++ call looks for a mangled symbol | Delete the header when Buildroot's glibc has the guards | webcam |

## Upstream platform guards to resolve (one path each)

Kanso's own `__KANSO__`/`KANSO_TARGET_PLATFORM_*` guards. Kanso compiles the
non-Kanso branch by accident today. For each: read both branches, keep the one
that's right for Kanso, delete the guard, note the decision in the commit.

| File | Owner |
|---|---|
| `src/kanso/kits/app/RegistrarDefs.cpp`, `src/kanso/kits/interface/Window.cpp` | L6 (G5), messaging paths |
| `src/kanso/kits/storage/CopyEngine.cpp`, `src/kanso/kits/storage/Resources.cpp`, `src/kanso/kits/storage/mime/database_support.cpp` | L5 (G4) |


## Closed shims

| ID | What | Closed by |
|---|---|---|
| S-00 | `Errors.h` redefined glibc `E*` macros with Kanso values (errno comparisons always false) | RT-013, commit 02bb38a |
| S-08 | `OS.h` `#define PAGESIZE` and `debug_printf` macro | RT-005/L1: `B_PAGE_SIZE` checked against `sysconf(_SC_PAGESIZE)` at load; `debug_printf` is a printf-checked function |
| S-07 | `storage/Elf.h` included `<elf.h>` and dropped the duplicate class/data constants. The header no longer defines `_ELF_H`, which hid glibc's `<elf.h>`. | RT-006 |
| S-12 | `InitTerminateLibBe.cpp` calls `pthread_atfork` directly | RT-006 |
