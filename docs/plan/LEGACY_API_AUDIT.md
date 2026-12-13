# Legacy Haiku API Elimination — Agent Handoff

**Generated:** 2026-12-12
**Scope:** Every call to a legacy Haiku kernel/userland API in `src/kanso/` that should be replaced with the Linux-native equivalent from `libs/libkanso/`.

The compat layer in `libs/libkanso/` already implements the Linux-native replacements (futex, pthread, eventfd+epoll, memfd, xattr, inotify, clock_gettime). The callers listed below still use the old Haiku names. Each call site must be rewritten to use the libkanso primitive directly — not shimmed, not wrapped, not `#define`'d away.

---

## Replacement Rules

| Legacy API | Replacement | Reference implementation |
|------------|-------------|--------------------------|
| `create_port` / `write_port` / `read_port` / `close_port` / `delete_port` | `eventfd` + `epoll` + shared ring (libkanso Port) | `libs/libkanso/port/port.cpp`, `Port.h` |
| `create_sem` / `acquire_sem` / `release_sem` / `delete_sem` / `acquire_sem_etc` | `futex(FUTEX_WAIT/WAKE/WAIT_BITSET)` | `libs/libkanso/sync/Sem.cpp`, `thread/Futex.h` |
| `create_sem(1, ...)` used as a mutex | Keep as `pthread_mutex` (BLocker pattern) | `libs/libkanso/sync/Mutex.cpp` |
| `create_sem` used as an rwlock (MultiLocker, RWLocker) | Keep as `pthread_rwlock` | `libs/libkanso/sync/RwLock.cpp` |
| `create_area` / `clone_area` / `delete_area` / `resize_area` | `memfd_create` + `mmap`, fd passed via `SCM_RIGHTS` | `libs/libkanso/area/areas.cpp`, `kanso_area.h` |
| `spawn_thread` / `resume_thread` / `kill_thread` / `wait_for_thread` | `pthread_create` + futex start gate; `pthread_join` | `libs/libkanso/thread/Thread.cpp` |
| `suspend_thread` | Park on a futex at a safe point — not `SIGSTOP` | `libs/libkanso/thread/Thread.cpp` |
| `rename_thread` | `prctl(PR_SET_NAME)` | direct syscall |
| `find_thread(NULL)` | `gettid()` | direct syscall |
| `snooze()` / `snooze_until()` | `clock_nanosleep(CLOCK_MONOTONIC, ...)` | `libs/libkanso/time/time.cpp` |
| `_kern_open` / `_kern_read` / `_kern_write` / `_kern_close` etc. | Standard POSIX: `open`, `read`, `write`, `close` | glibc |
| `_kern_read_stat` / `_kern_write_stat` | `fstat` / `fchmod` / `futimens` | glibc |
| `_kern_open_attr` / `_kern_read_attr` / `_kern_write_attr` | `fgetxattr` / `fsetxattr` / `flistxattr` | `libs/libkanso/fs/fs_attr.cpp` |
| `_kern_open_query` | PostgreSQL-backed VFS query | `libs/libkanso/fs/vfs_query_backend.cpp` |
| `_kern_start_watching` / `_kern_stop_watching` | `inotify_init1` + `inotify_add_watch` | `libs/libkanso/fs/node_monitor.cpp` |

---

## Work Packages

Each package is independent. Work them in priority order. **Do not change** `libs/libkanso/` (the compat layer itself), `libs/include/` (API headers), or `haiku-upstream/`. Only rewrite call sites.

After each package: `cmake --build build-guest` must succeed. Run `scripts/kanso-dev.sh` to push to the guest and smoke-test.

---

### P1 — Ports (IPC) — 113 call sites, 27 files

**Priority: HIGH** — ports are the core IPC mechanism. Every port call is a message path that should use the libkanso eventfd+epoll ring.

| Calls | File | Notes |
|------:|------|-------|
| 20 | `kits/app/Message.cpp` | Message delivery — core path |
| 14 | `kits/media/DataExchange.cpp` | Media kit IPC |
| 11 | `kits/app/Looper.cpp` | BLooper message pump |
| 9 | `servers/input_server/InputServer.cpp` | Input event dispatch |
| 7 | `kits/media/MediaRoster.cpp` | Media roster communication |
| 5 | `servers/app_server/EventStream.cpp` | App server event delivery |
| 5 | `kits/interface/Window.cpp` | Window message handling |
| 4 | `servers/app_server/DelayedMessage.cpp` | Delayed message queue |
| 4 | `kits/media/MediaNode.cpp` | Media node IPC |
| 3 | `servers/media/MediaServerApp.cpp` | Media server main loop |
| 3 | `servers/app_server/ServerApp.cpp` | Per-client server app |
| 3 | `libs/libkanso/compat/KMessage.cpp` | Kernel message compat |
| 3 | `kits/media/PortPool.cpp` | Port pool for media kit |
| 3 | `kits/app/LinkReceiver.cpp` | Server link protocol |
| 3 | `kits/app/Application.cpp` | App startup/shutdown |
| 2 | `servers/app_server/ServerWindow.cpp` | Server-side window |
| 2 | `servers/app_server/Desktop.cpp` | Desktop manager |
| 2 | `kits/media/TimeSource.cpp` | Media time source |
| 2 | `kits/media/MediaEventLooper.cpp` | Media event loop |
| 2 | `kits/app/AppMisc.cpp` | App utility functions |
| 1 | `servers/app_server/ClientTeamWatcher.cpp` | Client lifecycle |
| 1 | `kits/media/TimeSourceObject.cpp` | Time source object |
| 1 | `kits/media/ServiceFd.h` | Service fd header |
| 1 | `kits/media/DormantNodeManager.cpp` | Dormant node mgmt |
| 1 | `kits/app/DesktopLink.cpp` | Desktop link setup |

**Start with:** `kits/app/Looper.cpp` → `kits/app/Message.cpp` → `kits/app/Application.cpp` (the app kit message path is the foundation everything else depends on).

---

### P2 — Semaphores — 237 call sites, 51 files

**Priority: HIGH** — most are straightforward futex replacements but some are mutex/rwlock patterns that should stay pthread.

**Decision rule per call site:**
- `create_sem(1, ...)` used as a binary lock → `pthread_mutex_t`
- `create_sem(0, ...)` used as a signal/event → `futex`
- `create_sem(N, ...)` used as a counting semaphore → `futex`
- `acquire_sem_etc` with `B_ABSOLUTE_TIMEOUT` → `FUTEX_WAIT_BITSET` with `CLOCK_MONOTONIC`
- MultiLocker / RWLocker → `pthread_rwlock`

| Calls | File | Notes |
|------:|------|-------|
| 17 | `apps/glteapot/ObjectView.cpp` | GL rendering sync |
| 10 | `kits/media/SharedBufferList.cpp` | Shared media buffers |
| 10 | `apps/mandelbrot/FractalEngine.cpp` | Render thread sync |
| 9 | `apps/autoraise/AutoRaiseIcon.cpp` | Window raise timer |
| 8 | `apps/kansodepot/ui/MainWindow.cpp` | Package UI sync |
| 8 | `apps/expander/GenericThread.cpp` | Thread sync |
| 6 | `servers/app_server/MultiLocker.cpp` | RWLock — keep pthread_rwlock |
| 6 | `servers/app_server/DirectWindowInfo.cpp` | Direct window sync |
| 6 | `kits/support/Locker.cpp` | BLocker — keep pthread_mutex |
| 6 | `kits/support/JobQueue.cpp` | Job queue sync |
| 6 | `kits/shared/RWLocker.cpp` | RWLock — keep pthread_rwlock |
| 6 | `kits/network/libnetapi/SocketMessenger.cpp` | Net IPC sync |
| 6 | `kits/media/BufferGroup.cpp` | Buffer group sync |
| 6 | `kits/interface/Alert.cpp` | Alert dialog sync |
| 6 | `kits/app/Looper.cpp` | Looper internal sync |
| 6 | `apps/mail/Content.cpp` | Mail content loading |
| 6 | `apps/kansodepot/packagemanagement/ProblemWindow.cpp` | UI sync |
| 5 | `servers/registrar/ShutdownProcess.cpp` | Shutdown coordination |
| 5 | `kits/shared/BarberPole.cpp` | Animation sync |
| 5 | `bin/spybmessage/spybmessage.cpp` | Debug tool |
| 5 | `apps/showimage/Filter.cpp` | Image filter thread |
| 5 | `apps/kansodepot/packagemanagement/ResultWindow.cpp` | UI sync |
| 5 | `add-ons/mail_daemon/inbound_protocols/imap/IMAPConnectionWorker.cpp` | IMAP sync |
| 4 | `servers/registrar/EventQueue.cpp` | Event queue sync |
| 4 | `kits/media/Controllable.cpp` | Media controllable |
| 4 | `kits/media/AdapterIO.cpp` | Adapter I/O sync |
| 4 | `kits/interface/PrintJob.cpp` | Print job sync |
| 4 | `kits/interface/PopUpMenu.cpp` | Menu popup sync |
| 4 | `apps/kansodepot/ui/PackageContentsView.cpp` | UI sync |
| 4 | `apps/icon-o-matic/generic/support/Debug.cpp` | Debug support |
| 4 | `apps/expander/PasswordAlert.cpp` | Password dialog |
| 4 | `apps/deskcalc/CalcView.cpp` | Calculator sync |
| 4 | `apps/Deskbar/Switcher.cpp` | App switcher sync |
| 3 | `servers/app_server/Desktop.cpp` | Desktop sync |
| 3 | `preferences/shortcuts/EditWindow.cpp` | Shortcut editor |
| 3 | `kits/media/SoundPlayer.cpp` | Sound playback sync |
| 3 | `kits/media/MediaExtractor.cpp` | Media extraction |
| 3 | `kits/interface/MenuBar.cpp` | Menu bar sync |
| 3 | `kits/interface/Bitmap.cpp` | Bitmap sync |
| 3 | `apps/serialconnect/SerialApp.cpp` | Serial app sync |
| 3 | `apps/powerstatus/DriverInterface.cpp` | Power sync |
| 3 | `apps/activitymonitor/ActivityView.cpp` | Activity sync |
| 2 | `servers/app_server/ServerWindow.cpp` | Server window |
| 2 | `servers/app_server/EventStream.cpp` | Event stream |
| 2 | `kits/media/ChunkCache.cpp` | Media chunk cache |
| 1 | `servers/app_server/ServerApp.cpp` | Server app |
| 1 | `servers/app_server/MessageLooper.cpp` | Message looper |
| 1 | `kits/interface/Window.cpp` | Window |
| 1 | `kits/interface/PrivateScreen.cpp` | Screen |
| 1 | `apps/powerstatus/ACPIDriverInterface.cpp` | ACPI |

---

### P3 — Areas (shared memory) — 68 call sites, 18 files

**Priority: MEDIUM** — mostly in the media kit and app_server shared buffer paths.

| Calls | File | Notes |
|------:|------|-------|
| 14 | `kits/media/MediaRoster.cpp` | Media roster shared mem |
| 7 | `servers/app_server/ClientMemoryAllocator.cpp` | Client bitmap memory |
| 5 | `kits/media/MediaDefs.cpp` | Media definitions |
| 4 | `servers/app_server/DirectWindowInfo.cpp` | Direct window buffer |
| 4 | `kits/media/SharedBufferList.cpp` | Shared buffer list |
| 4 | `kits/media/ParameterWeb.cpp` | Parameter web sharing |
| 4 | `kits/media/MediaNode.cpp` | Media node buffers |
| 4 | `kits/app/ServerMemoryAllocator.cpp` | Server mem allocator |
| 3 | `kits/media/TimeSource.cpp` | Time source shared area |
| 3 | `kits/media/Buffer.cpp` | Media buffer |
| 3 | `kits/app/Message.cpp` | Large message transfer |
| 2 | `servers/app_server/EventStream.cpp` | Event stream |
| 2 | `servers/app_server/Desktop.cpp` | Desktop |
| 2 | `kits/media/RealtimeAlloc.cpp` | Realtime allocator |
| 2 | `kits/media/MediaFiles.cpp` | Media files |
| 2 | `kits/media/FileInterface.cpp` | File interface |
| 2 | `kits/media/Controllable.cpp` | Controllable |
| 2 | `kits/media/BufferGroup.cpp` | Buffer group |

**Start with:** `servers/app_server/ClientMemoryAllocator.cpp` and `kits/app/ServerMemoryAllocator.cpp` — the app_server ↔ client shared memory path is the most exercised.

---

### P4 — Threads — 253 call sites, 80+ files

**Priority: MEDIUM** — many are in apps where the pattern is simple (`spawn_thread` + `resume_thread` → `pthread_create`), but watch for `suspend_thread` which needs a futex park.

Top files by call count (see the full list above in the grep output):

| Calls | File | Notes |
|------:|------|-------|
| 8 | `servers/app_server/EventDispatcher.cpp` | Event dispatch threads |
| 8 | `apps/text_search/Grepper.cpp` | Search threads |
| 8 | `apps/expander/GenericThread.cpp` | Generic thread wrapper |
| 7 | `servers/registrar/ShutdownProcess.cpp` | Shutdown worker |
| 6 | `kits/tracker/InfoWindow.cpp` | Info window thread |
| 6 | `kits/network/libnetapi/SocketMessenger.cpp` | Network threads |
| 5 | `servers/app_server/LinuxKMSHWInterface.cpp` | KMS vsync thread |
| 5 | `kits/network/libnetapi/linux/UrlRequest.cpp` | URL request thread |
| 5 | `kits/interface/PopUpMenu.cpp` | Menu tracking thread |
| 5 | `apps/processcontroller/ProcessController.cpp` | Process listing |
| 5 | `apps/kansodepot/ui/UserLoginWindow.cpp` | Login worker |
| 5 | `apps/autoraise/AutoRaiseIcon.cpp` | Auto-raise worker |

**Pattern:** Most follow `thread_id t = spawn_thread(func, name, priority, data); resume_thread(t);` — replace with `pthread_create(&t, NULL, func, data)` + `prctl(PR_SET_NAME)`.

---

### P5 — `_kern_*` syscalls — 113 call sites, 22 files

**Priority: HIGH** — these are direct Haiku kernel calls that must become POSIX/Linux.

| Calls | File | Replacement |
|------:|------|-------------|
| 23 | `kits/storage/Entry.cpp` | POSIX `open`/`openat`/`stat`/`unlink`/`rename` |
| 19 | `kits/storage/Node.cpp` | POSIX `fstat`/`fchmod`/`futimens` |
| 12 | `kits/storage/Directory.cpp` | POSIX `opendir`/`readdir`/`mkdirat` |
| 11 | `kits/storage/File.cpp` | POSIX `open`/`read`/`write`/`ftruncate` |
| 7 | `bin/catattr/catattr.cpp` | `fgetxattr`/`flistxattr` |
| 5 | `kits/storage/NodeMonitor.cpp` | `inotify_add_watch`/`inotify_rm_watch` |
| 5 | `bin/mvattr/mvattr.cpp` | `fgetxattr`/`fsetxattr`/`fremovexattr` |
| 4 | `kits/storage/Query.cpp` | VFS query backend |
| 3 | `apps/pulse/PulseView.cpp` | `/proc/stat` or `sysinfo` |
| 3 | `apps/processcontroller/ProcessController.cpp` | `/proc` filesystem |
| 2 | `bin/rmattr/rmattr.cpp` | `fremovexattr` |
| 2 | `bin/addattr/addAttr.cpp` | `fsetxattr` |
| 2 | `apps/pulse/CPUButton.cpp` | `/proc/stat` |
| 1 | `kits/storage/Volume.cpp` | `statvfs` |
| 1 | `kits/storage/SymLink.cpp` | `readlinkat` |
| 1 | `kits/storage/storage_support.cpp` | POSIX helpers |
| 1 | `kits/storage/Path.cpp` | `realpath` |
| 1 | `kits/network/libnetapi/NetworkSettings.cpp` | Standard net ioctls |
| 1 | `bin/shutdown/shutdown.cpp` | `reboot(2)` |
| 1 | `apps/pulse/PulseApp.cpp` | `/proc` |

**Start with:** The storage kit (`Entry.cpp`, `Node.cpp`, `Directory.cpp`, `File.cpp`) — 65 calls in 4 files, all straightforward POSIX replacements.

---

### P6 — `snooze()` / `snooze_until()` — 96 call sites, 55 files

**Priority: LOW** — simple mechanical replacement: `snooze(usecs)` → `clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL)` or the libkanso wrapper.

Spread thinly across many files (1–6 calls each). Do these last as a bulk pass.

---

## Verification

After all packages are complete, this grep must return zero hits on `src/kanso/` (excluding `libs/include/` API headers and test fixtures):

```bash
grep -rn 'create_port\|write_port\|read_port\|close_port\|delete_port\|create_sem\|acquire_sem\|release_sem\|delete_sem\|create_area\|clone_area\|delete_area\|spawn_thread\|resume_thread\|suspend_thread\|kill_thread\|wait_for_thread\|_kern_\|snooze(' \
  src/kanso/ --include="*.cpp" --include="*.h" \
  | grep -v 'haiku-upstream\|libs/include\|libs/libkanso'
```

---

## Rules

1. **Never raw `clone3` for threads.** Always `pthread_create`. glibc must create every thread or TLS, errno, malloc arenas, and stack guards break.
2. **BLocker stays `pthread_mutex`.** Do not convert to futex.
3. **MultiLocker / RWLocker stay `pthread_rwlock`.** Do not convert to futex.
4. **No shims.** Don't `#define create_sem(...)` to something else. Rewrite the call site.
5. **No `shm_open`.** Areas use `memfd_create` + `mmap`. The fd is passed via `SCM_RIGHTS`.
6. **No POSIX `sem_t`.** Counting semaphores use `futex` directly.
7. **Compile after every file.** `cmake --build build-guest` must pass.
8. **Test on the guest.** `scripts/kanso-dev.sh` pushes changed binaries; `scripts/kanso-app-smoke.sh` runs the smoke tests.
9. **Keep Haiku copyrights.** Only change the API calls, not the copyright headers.
10. **One commit per work package** (P1, P2, etc.) or per logical sub-group within a package.
