<p align="center">
  <img src="docs/assets/kanso_os_icon.svg" alt="Kanso OS katana-Ø logo" width="220">
</p>

# Kanso OS

**簡素 — simplicity by eliminating everything unnecessary.**

**Kanso OS** is a Linux-native operating system built on the [Haiku](https://haiku-os.org) application kits. An unmodified Linux kernel handles drivers, scheduling, and memory management; everything above the syscall boundary is Kanso. Native C++17 kits preserve Haiku's desktop behaviour and application model while Linux mechanisms replace the primitives underneath.

Kanso carries no distro middleware. No systemd, no udev, no D-Bus system bus, no X11, no Wayland compositor, no `/etc` config sprawl.

- **Active development.** A capability-based multi-user system and a low-bloat package-management VFS are in final verification, with changes landing continuously.
- **Performance work.** Bloated system components are being replaced to cut memory use and improve responsiveness.
- **Application expansion.** Apps and ports live in the [Kanso App Store](https://github.com/AiLang-Author/Kanso-App-Store) repository, one folder per app. Many Linux applications already run on Kanso.
- **MailHound replaces the legacy mail daemon.** A Thunderbird-based native mail client with modern protocol support (OAuth, IMAP IDLE) replaces Haiku's Mail application.
- **Small base image.** The base install targets under 2 GB including firmware and drivers — no manual driver installation required. A minimal set of bundled applications grows through the repository over time.

## Current Status

- Boots on bare-metal hardware (AMD Phenom II x86-64, Radeon R9 290X).
  Hardware database, PCs and peripherals: https://kansoos.com/hardware.
  Anyone can search it; adding entries takes a free account.
- Post-POST boot completes in roughly 10 seconds.
- DRM/KMS owns desktop scanout; `fbdev` remains the bring-up fallback.
- `input_server` reads `evdev` directly; `app_server` owns the display.
- PipeWire and ALSA provide HDMI and jack-sense audio through `media_server`.
- PostgreSQL-backed VFS handles transactional metadata, attributes, and indexes.
- Firefox/Iceweasel runs with Kanso-native widget integration and streams HD YouTube.
- Live desktop footprint stays under 1 GB RAM: `app_server` ~65 MB, entire base OS plus desktop ~250 MB.
- `kanso-tools on` lets programs in `.local/bin`, `.cargo`, `go`, and the other tool folders run outside FileTree's permissions.

## Architecture at a Glance

| Kanso primitive | Linux mechanism |
|---|---|
| Ports (IPC) | `io_uring` submission/completion rings or `eventfd` + `epoll` |
| Semaphores | `futex` wait/wake and timed wait-bitset operations |
| Areas (shared memory) | `memfd_create` + `mmap`; `process_vm_*` where cross-process access is required |
| Threads | glibc `pthread_create` with futex start gates, `gettid`, `tgkill`, and `prctl(PR_SET_NAME)`; glibc—not `clone3`—creates threads |
| Teams / processes | `posix_spawn` or `fork` + `pidfd_open`, `pidfd_send_signal`, `waitid(P_PIDFD)` |
| `wait_for_objects` | `epoll_create1` + `eventfd` |
| Node monitoring | `inotify_init1` + `inotify_add_watch` |
| Filesystem attributes | `fsetxattr` / `fgetxattr` / `flistxattr`, heading toward PostgreSQL-backed VFS |
| Display / input | DRM/KMS + `libdrm`, `fbdev` fallback; direct `evdev` |
| Init / supervision | AOS Init: AILang PID 1 plus ServiceDaemon |
| Native desktop apps | Tracker, Deskbar, Terminal, `media_server`, and native Iceweasel |

Linux syscalls provide the performance-critical substrate. glibc handles file I/O, networking, strings, math, and threads. The goal is mapping each Haiku primitive to the Linux mechanism that fits best, not recreating Haiku's kernel API.

## The Zero-Parts Rule

Kanso deliberately does not ship:

- systemd or another legacy service supervisor
- udev or a userspace node-manager sprawl
- D-Bus as a system bus
- X11 or a Wayland compositor
- out-of-tree kernel modules or DKMS shims
- `libroot` or other compatibility shims around a non-native libc
- musl or Haiku kernel ABI emulation

## Repository Layout

```text
src/
  haiku-upstream/   # Read-only Haiku source reference (submodule)
  linux-upstream/   # Read-only Linux kernel-header reference (submodule)
  kanso/            # All new and ported code
    kits/           # Application kits: app, interface, storage, support
    servers/        # System servers: app_server, registrar, input_server
    apps/           # Desktop apps: Tracker, Deskbar, Terminal
    libs/           # libkanso and compatibility headers
    init/           # AOS Init: AILang PID 1 and ServiceDaemon
    tools/          # Build tools and test harnesses
docs/
  plan/             # Master plan, task graph, agent specs
  analysis/         # Dependency analysis reports
  bridge-archive/   # Historical prototype documentation
  assets/           # Branding assets
scripts/            # Build automation and CI helpers
config/             # Buildroot defconfig and CMake toolchain files
```

The two upstream directories are read-only submodules. All implementation work goes under `src/kanso/`.

## Documentation

- [Master plan](docs/plan/MASTER_PLAN.md)
- [Stub audit and Linux mapping](docs/plan/STUB_AUDIT.md)
- [Planning documents](docs/plan/)
- [Dependency analysis](docs/analysis/)
- [Historical bridge archive](docs/bridge-archive/)

## Attribution

Kanso OS is derived from [Haiku](https://haiku-os.org) and is not the official Haiku distribution. Original copyright lines naming Haiku, Inc. are preserved. App signatures, `__HAIKU__`, `libbe`, and `user.haiku.*` compatibility prefixes remain as part of the implementation contract.

## License

Kanso OS code is MIT licensed; see [LICENSE](LICENSE). Code from Haiku, Mozilla, Linux, glibc and other projects keeps its own license; see [THIRD_PARTY.md](THIRD_PARTY.md).
