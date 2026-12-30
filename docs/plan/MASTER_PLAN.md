# Kanso OS — Master Plan

**Updated:** 2026-12-12
**Architecture:** Linux kernel, glibc, native ELF, x86-64 (ARM64 deferred)
**Init system:** AOS Init (AILang PID 1, PG-driven service registry)
**Source tree:** 4,400 C++/H files, 53 AILang programs, 116 CMake build files

---

## Fixed Architectural Decisions

These are non-negotiable. Do not revisit.

| Decision | Rationale |
|----------|-----------|
| Linux kernel (not Haiku kernel) | Kanso is a Linux-native OS with Haiku's userland UX |
| glibc (not musl, not libroot) | POSIX layer provided by glibc; libroot replaced by libkanso |
| Native ELF (not Haiku's modified ELF) | Standard Linux dynamic linker; no runtime_loader |
| x86-64 only (ARM64 deferred) | ARM64 requires AILang compiler backend — deferred to post-v1 |
| No Haiku kernel compatibility layer | Direct replacement, not emulation |
| AOS Init (not systemd, not OpenRC) | AILang PID 1 + PG-driven ServiceDaemon |
| Ports / IPC | eventfd + epoll + shared ring; Unix domain sockets for connection setup, discovery, and SCM_RIGHTS |
| Areas | memfd_create + mmap, fd passed with SCM_RIGHTS. Not shm_open |
| Semaphores | futex (FUTEX_WAIT / FUTEX_WAKE / FUTEX_WAIT_BITSET). BLocker stays pthread_mutex. MultiLocker stays pthread_rwlock |
| Threads | pthread_create with a futex start gate. Never raw clone3 |
| Teams | posix_spawn or fork, then pidfd_open, pidfd_send_signal, waitid(P_PIDFD) |
| CMake replaces Jam | All Jam files deleted; CMake for all C++ builds |
| xattr replaces typed attributes | Linux extended attributes on ext4; sidecar fallback for >4KB |
| inotify replaces node monitoring | watch_node reimplemented over inotify |
| Display | DRM/KMS primary, fbdev fallback; app_server owns the glass |
| Input | Direct evdev; input_server owns device nodes |
| VFS | PostgreSQL-backed transactional metadata, attributes, and indexes |

---

## Current State (2026-12-12)

Kanso boots on real bare-metal hardware and runs a full desktop. The system is usable, with a login screen, multi-user accounts, audio, web browsing, and 46 ported applications.

### What works

- **Boot:** 10-second post-POST boot on AMD Phenom II x86-64 / Radeon R9 290X
- **Display:** DRM/KMS owns scanout; fbdev is the bring-up fallback. app_server renders the desktop
- **Input:** input_server reads evdev directly
- **Audio:** PipeWire and ALSA through media_server (HDMI and jack-sense)
- **IPC:** eventfd + epoll + shared ring in libkanso/port/. BLooper, BMessage, BMessenger all work
- **Init:** AOS Init with LoginScreen, Sessions, AccountGate, DeviceBroker, BootSplash, ServiceDaemon
- **Multi-user:** Login screen, account management, per-user desktop sessions (just landed)
- **VFS:** PostgreSQL-backed VFS with transactional metadata, attributes, indexes, capabilities, and file-tree exports
- **Desktop:** Tracker, Deskbar, Terminal, 46 apps, 19 preference panels
- **Browser:** Firefox/Iceweasel with Kanso-native widget integration, WebGL (OpenGL ES), HD YouTube
- **Memory footprint:** Under 1 GB RAM live; app_server ~65 MB, full base OS + desktop ~250 MB

### Infrastructure

- **15 kits compile:** app, interface, libbe, locale, mail, media, midi, network, opengl, shared, storage, support, textencoding, tracker, translation
- **8 system servers:** app_server, input_server, mail, media, mount, net_server, registrar, srv_tests
- **46 applications ported** (plus 19 preference panels)
- **Build pipeline:** kanso-buildroot.sh, kanso-dev.sh (edit/run loop), kanso-stage.sh, kanso-app-smoke.sh
- **libkanso** replaces libroot with native Linux implementations: sync/ (futex Sem, Mutex, RwLock), thread/ (pthread + futex), port/ (eventfd + epoll), area/ (memfd_create + mmap), fs/ (xattr, inotify, VFS sessions), image/ (dlopen), time/, core/

---

## Completed Milestones

### M0 — Bootstrap
All done. Git repo with retained files, CMake builds everything, Buildroot produces bootable x86-64 rootfs. Zero Jam files remain.

| Task | Status |
|------|--------|
| BUILD-001 (repo setup) | done |
| BUILD-002 (kit compilation, 311 archives) | done |
| BUILD-006 (Buildroot rootfs) | done |
| BUILD-010 (Jam file cleanup) | done |
| TX-018 (kernel add-on removal) | done |
| TX-019 (tools/fs_shell deletion) | done |

### M1 — libroot Replacement
All done. libroot deleted, replaced by libkanso with native Linux implementations. glibc provides the POSIX layer.

| Task | Status |
|------|--------|
| RT-001 (POSIX symbols via glibc) | done |
| RT-002 (_kern_* removal from retained libroot) | done |
| RT-003 (os/ cleanup) | done |
| RT-004 (native types) | done |
| RT-013 (error codes, B_FROM_POSIX_ERROR) | done |
| RT-014 (strerror for status_t) | done |
| BUILD-004 (native binary runs on Linux) | done |

### M3 — IPC Foundation
Done. BLooper, BMessage, BMessenger work on eventfd + shared ring. Apps launch and exchange messages. Registrar discovered at socket path.

| Task | Status |
|------|--------|
| IPC-001 (eventfd + ring BLooper) | done |
| IPC-002 (SendMessage/SendReply on rings) | done |
| IPC-003 (BMessenger remote team discovery) | done |
| IPC-005 (discovery under /run/kanso/) | done |

### M4 — Shared Memory
Done. libkanso/area/ provides memfd_create + mmap. app_server and clients share buffers.

| Task | Status |
|------|--------|
| TX-015 (create_area → memfd_create + mmap) | done |
| GFX-003 (ClientMemoryAllocator) | done |
| GFX-010 (BBitmap shared buffers) | done |

### M5 — System Services (partial)
Server infrastructure works. Registrar runs, app_server accepts connections, node monitoring delivers events.

| Task | Status |
|------|--------|
| RT-012 (BLaunchRoster) | done |
| IPC-004 (LinkSender/LinkReceiver on ring) | done |
| IPC-006 (listening socket, per-client rings) | done |
| GFX-005 (AppServer init) | done |
| GFX-006 (MessageLooper on epoll) | done |
| INIT-010 (well-known socket paths) | done |
| INIT-013 (BLaunchRoster discovery) | done |
| FS-003 (inotify node monitoring) | done |
| FS-004 (BVolumeRoster) | done |
| TX-014 (direct port consumers) | in progress — compat layer wraps, 174 port calls remain |
| TX-022 (wait_for_objects → epoll) | in progress — 93 wait calls remain |

### M6 — Display + Input
Done. DRM/KMS is primary, fbdev is fallback. evdev input works. Desktop renders on real hardware.

| Task | Status |
|------|--------|
| GFX-001 (fbdev) | done |
| GFX-002 (evdev) | done |
| GFX-004 (ScreenManager + LinuxFBHWInterface) | done |
| GFX-008 (app_server reads input) | done |
| GFX-011 (Haiku HW backends deleted) | done |
| GFX-012 (DRM/KMS) | done |
| GFX-013 (overlay deletion) | done |
| IPC-011 (input wakeup) | done |
| FS-001 (xattr attributes) | done |
| FS-002 (large attributes via sidecar) | done |
| FS-005 (BMimeType + shared-mime-info) | done |

### M7 — Desktop Shell
Done. Tracker, Deskbar, and Terminal run. User can browse directories and open files.

| Task | Status |
|------|--------|
| BUILD-011 (tracker kit) | done |
| IPC-007 (registrar discovery + protocol) | done |
| IPC-010 (load_image errors) | done |
| FS-006 (BQuery stubbed, Tracker launches) | done |

### M9 — Init + Build
Done. AOS Init runs as PID 1, starts PostgreSQL, populates services, launches the full desktop via ServiceDaemon. Well beyond the original 5-gap spec — now includes login screen, sessions, account management, device brokering, and boot splash.

| Task | Status |
|------|--------|
| INIT-001 (Kanso init sources) | done |
| INIT-002 (arch-conditional syscalls) | done |
| INIT-003 (depends_on in ServiceDaemon) | done |
| INIT-004 (run_as enforcement) | done |
| INIT-005 (env_vars) | done |
| INIT-006 (readiness notification) | done |
| INIT-007 (graceful shutdown) | done |
| INIT-009 (services in PG table) | done |
| INIT-012 (Haiku launch_daemon deleted) | done |
| BUILD-005 (bootable image pipeline) | done |
| BUILD-009 (CI pipeline) | done |

### M10 — Advanced Features (partial)

| Task | Status |
|------|--------|
| IPC-009 (media kit IPC) | done — PipeWire/ALSA through media_server |
| GFX-012 (DRM/KMS) | done — shipped ahead of schedule |
| INIT-008 (conditional launch) | done |
| INIT-014 (exponential backoff) | done |
| TX-023 (libnetapi review) | in progress — kits/network exists, not fully ported |
| FS-007 (BQuery + live queries) | in progress — query_scan exists; document_query parses one comparison for it |

---

## Remaining Work

### Legacy API cleanup (~1,000 call sites)

The compat layer in libkanso wraps legacy Haiku APIs so the desktop runs today. The remaining work is converting each call site to use the native Linux primitive directly.

| Legacy API | Remaining calls | Native replacement |
|-----------|----------------|-------------------|
| `create_port` / `write_port` / `read_port` | 174 | libkanso Port (eventfd + epoll + ring) |
| `create_sem` / `acquire_sem` / `release_sem` | 244 | libkanso Sem (futex) |
| `create_area` / `clone_area` / `delete_area` | 86 | libkanso areas (memfd_create + mmap) |
| `_kern_*` syscall wrappers | 316 | glibc / direct Linux syscalls |
| `spawn_thread` / `resume_thread` / `suspend_thread` | 190 | libkanso Thread (pthread_create + futex) |
| `wait_for_objects` / `wait_for_thread` | 93 | epoll + eventfd / pidfd |
| `load_image` | 13 | posix_spawn / fork+exec |

These calls are concentrated in the kits (interface, app, media, storage) and system servers. Each can be converted independently. The desktop runs today through the compat wrappers; this work improves correctness and removes the compat layer.

### VFS Phase 2/3 — in progress

PostgreSQL-backed VFS is active development. 23 AILang programs in `src/kanso/vfs/`. Current work:

- **Capabilities and RLS** (row-level security for multi-user file access)
- **File-tree exports** (exposing VFS contents to POSIX paths)
- **Package activation** (VFS-based package management)
- **Query backend** (live queries via PG LISTEN/NOTIFY)

### Multi-user accounts — in progress

Login screen, AccountGate, Sessions, and Passwd just landed. Current work:

- Running the desktop as the signed-in account (just landed: `fefe165`)
- Multi-session support (switching between logged-in users)
- Hibernate/suspend (deferred to real hardware at 10.42.0.240)

### Application expansion — ongoing

46 apps and 19 preference panels ported. Ongoing:

- **MailHound** — Thunderbird-based mail client. It lives in the Kanso App Store repo (`Internet-Networking/mailhound`) and runs jailed like Iceweasel (JAIL-001)
- **Kanso App Store** (`~/Kanso-App-Store`) — one folder per app, `<Category>/<app>/`, plus the packaging tools in `App-Store-Scripts-Tools-Packager/`
- **libnetapi** — network kit exists but not fully ported (kits/network/)
- Additional app ports from the Haiku catalog

---

## Critical Path

The original critical path (IPC-001 → downstream) is complete. Current bottlenecks:

1. **Legacy API cleanup** — 1,000+ compat call sites. Not blocking functionality but blocks removing the compat layer. Can be parallelized across kits/servers.
2. **VFS Phase 2/3** — PostgreSQL-backed VFS is the most complex remaining subsystem. Capabilities, RLS, and package activation must all work together.
3. **Multi-user hardening** — Sessions and account isolation just landed; edge cases and permission enforcement need testing on the real hardware.

---

## The Zero-Parts Rule

Kanso deliberately does not ship:

- systemd or another legacy service supervisor
- udev or a userspace node-manager sprawl
- D-Bus as a system bus
- X11 or a Wayland compositor
- out-of-tree kernel modules or DKMS shims
- `libroot` or other compatibility shims around a non-native libc
- musl or Haiku kernel ABI emulation

---

## Risk Register

| # | Risk | Severity | Status |
|---|------|----------|--------|
| R1 | ~~ARM64 AILang compiler~~ | DEFERRED | Entire M11 deferred to post-v1 |
| R2 | ~~BLooper eventfd + ring on critical path~~ | RESOLVED | IPC stack works; desktop runs |
| R3 | ~~Port consumer count underestimated~~ | RESOLVED | Compat layer wraps all 174 remaining calls; cleanup is incremental |
| R4 | Legacy API compat layer hides bugs | MEDIUM | 1,000+ call sites use compat wrappers. Functional but may mask ordering or lifetime bugs that only surface under load |
| R5 | VFS Phase 2/3 complexity | MEDIUM | PG-backed VFS with capabilities, RLS, file-tree exports, and package activation is the largest remaining subsystem |
| R6 | Multi-user session isolation | MEDIUM | Login and account switching just landed; permission boundaries under active testing |
| R7 | Real hardware regression | LOW | Development mostly on QEMU; Phenom II bare-metal at 10.42.0.240 is the reference target |

---

## Repository Layout

```text
src/
  haiku-upstream/   # Read-only Haiku source reference (submodule)
  linux-upstream/   # Read-only Linux kernel-header reference (submodule)
  kanso/            # All new and ported code (4,400 C++/H files)
    kits/           # 15 kits: app, interface, libbe, locale, mail, media,
                    #   midi, network, opengl, shared, storage, support,
                    #   textencoding, tracker, translation
    servers/        # 8 servers: app_server, input_server, mail, media,
                    #   mount, net_server, registrar, srv_tests
    apps/           # 46 ported applications
    preferences/    # 19 preference panels
    add-ons/        # Translators, media add-ons, mail daemon
    libs/           # libkanso (sync, thread, port, area, fs, image,
                    #   time, core, compat, device), agg, hw, icon, mapm
    init/           # AOS Init (53 AILang programs)
    vfs/            # PostgreSQL-backed VFS (23 AILang programs)
    data/           # MIME database, directory attributes
docs/
  plan/             # This plan, task graph, agent specs
  analysis/         # Dependency analysis reports
  bridge-archive/   # Historical prototype documentation
  assets/           # Branding assets
scripts/            # 17 kanso-* build/deploy/test scripts
config/             # Buildroot defconfig and CMake toolchain files
```

---

## File Index

| File | Contents |
|------|----------|
| `MASTER_PLAN.md` | This document |
| `TASK_GRAPH.json` | Original tasks with effort, prereqs, acceptance, file lists |
| `DEPENDENCY_GRAPH.json` | Original dependency edges |
| `STUB_AUDIT.md` | Stub audit and Linux syscall mapping |
| `SHIM_REGISTER.md` | Compat shim register with exit plans |
| `IPC_TRANSPORT.md` | Ports/messaging/cross-process memory design |
| `link_baseline.txt` | Undefined symbol count baseline |
| `agents/` | Per-agent task details (historical) |

---

## ARM64 *(DEFERRED — out of scope for v1)*

> All 4 ARM64 tasks (39 person-days) are deferred. The AILang ARM64 code generation backend (BUILD-008, 30d) has not started. ARM64 work will begin after x86-64 Kanso is stable.
>
> **Deferred tasks:** BUILD-008 (AILang ARM64 backend, 30d), BUILD-007 (ARM64 Buildroot, 2d), INIT-011 (ARM64 syscall table, 5d), GFX-014 (ARM64 input adaptation, 2d).
