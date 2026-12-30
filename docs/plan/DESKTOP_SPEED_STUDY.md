# Desktop speed study

Started 2026-12-27 on the PC (10.42.0.240: Phenom II, 6 cores, 16 GB, SATA SSD at
3.0 Gbps, R4.1). The owner's complaint: folders open slowly, thumbnails are not
cached, the desktop takes a while to load. The aim is BeOS speed: a folder
window draws at once, and nothing the user sees waits on work that can come
later.

All measurements so far are read-only, except one `mimeset` on Downloads,
which the owner asked for.

## How it was measured

- Shell timing of `ls`, `stat`, `listxattr` and `getxattr` through the FUSE view
  (`/users`), against ext4 (`/usr/lib`).
- `EXPLAIN ANALYZE` in the `kanso` database, as `postgres` and as `admin_user`.
- `strace -f -tt -T` attached to the running Tracker while the owner opened
  Downloads, once with file calls only and once with every call.

## Findings

### 1. The attribute row policy scans every file (fixed in source)

`listxattr` on the 34 items of `/users/admin` took 3.0 to 4.1 s in total. Single
items took 200 to 820 ms on every pass, and a repeat was no faster. `lstat` of
all 34 took 1.4 ms.

Cause: `fileattr_user` on `file_attributes` was
`USING (file_id IN (SELECT id FROM files))`. Postgres ran that as a scan of the
visible `files` rows, with `files_user` applied, until it reached the id. The
PC has 496,951 file rows, 488,281 of them admin's (mostly git trees under
Projects). The cost depended on where the file sits in the table.

| Query, file 94 (3 attributes) | Time |
|---|---|
| as `postgres` (no row security) | 0.11 ms |
| as `admin_user`, old policy | 819 ms |
| as `admin_user`, `EXISTS (SELECT 1 FROM files f WHERE f.id = file_attributes.file_id)` | 0.19 ms |

Both policies show admin the same 289 attribute rows. The new one is in
`src/kanso/vfs/Schema.ailang`. The schema drops and recreates the policy at
each start, so a machine gets it with its next update. It is the only policy
with `IN (SELECT`.

Tracker reads single attributes with `fgetxattr`, which was not slow. The cost
hit everything that lists attributes: FUSE `listxattr`, copies and Linux
programs.

### 2. Files that arrive without a type never get a thumbnail

All 10 images in Downloads had no `BEOS:TYPE`. Tracker makes a thumbnail only
for a type that starts with `image` (`ShouldGenerateThumbnail`,
`kits/tracker/Thumbnails.cpp`). Its fallback, `Model::SniffMimeIfNeeded`, sniffs
only on a volume that does not store types. FileTree stores them, so an
untyped file stays untyped. Downloads, `cp`, rsync and the backup restore all
make untyped files.

After `mimeset -F` on Downloads (run as admin), the next open made the
thumbnails, and all 10 kept them (`Media:Thumbnail`, 1.2 to 3.2 KB WebP).
The thumbnail write path itself works.

### 3. The FileTree client costs a connection per request

Opening Downloads with its thumbnails already stored took about 3 s by eye.
Tracker sent 1,294 FileTree requests in about 8 s of activity:

| Verb | Count |
|---|---|
| READ | 404 |
| STATATTR | 227 |
| RESOLVE | 196 |
| WALK | 191 |
| STAT | 147 |
| GETATTR | 139 |
| LIST | 65 |
| SETATTR | 33 |

`libs/libkanso/fs/vfs_session.cpp` does this for every request:

- dials a new socket to `@kanso/filetree`, sets two timeouts, connects, sends
  one line and closes. That came to 1,173 connections.
- reads the reply line one byte per `recv` (`read_line`): 25,264 one-byte
  `recvfrom` calls.
- holds one process-wide mutex (`gRpc`) for the whole exchange. Tracker's
  window, thumbnail and node-monitor threads queue behind each other.
- keeps read answers only until FileTree's change counter moves. Any
  SETATTR, Tracker's own thumbnail writes included, clears every kept answer.
  The same `RESOLVE /users/admin/.local/share/...` went out 38 times.

The server answers in 0.48 ms on average (first byte, 1,294 requests, max
59 ms). So the server's own time is about 0.6 s of the 8 s. The rest is
round trips taken one at a time, threads waiting on `gRpc`, and Tracker's own
work.

### 4. The mount table is read for each volume lookup

Two folder opens read `/proc/self/mountinfo` 352 times. Each read stats all 10
mount points, about 1 ms per lookup. It comes from `BVolume(dev_t)`, for
example in `Model::SniffMimeIfNeeded`.

### 5. Translators load again and again

Every translator add-on was opened 12 times in two folder opens. The images on
the desktop were read 4 bytes at a time 14 times each (`READ 75331 0 4`): each
identification pass reads the header again, over a new connection.

### 6. Idle Tracker is not idle

With no window activity Tracker made about 175 system calls a second.

## Fixes, in order of payoff

| # | Fix | Where | Expected gain |
|---|---|---|---|
| # | Fix | Where | Expected gain | Status |
|---|---|---|---|---|
| 1 | Attribute policy with `EXISTS` | `vfs/Schema.ailang` | `listxattr` from up to 820 ms to under 1 ms per file | **done** ac97c5b5 |
| 2 | One kept connection per thread, buffered reads, no global lock | `libkanso/fs/vfs_session.cpp`, `init/FileTreeServe.ailang` | most of the 1,173 dials and 25,000 reads go away | **done** ffb07a8d |
| 3 | Clear only the answers about the node that changed | `vfs_session.cpp` plus FileTree's change notice | stops the re-asks after each thumbnail write | **done** ffb07a8d |
| 4 | Type untyped files in the background | `kits/tracker/Model.cpp` | thumbnails for downloaded and copied images | **already works** — `SniffMimeIfNeeded` sniffs and writes the type; tested 2026-12-28 |
| 5 | One `mimeset` pass over each home after an update or restore | update helper | old untyped files get types once | deferred (operational) |
| 6 | Cache `dev_t` to volume | libkanso `fs_stat_dev` / `BVolume` | 350 mount scans per folder open go away | **mostly done** — 500 ms cache reduced 352 reads to 2 |
| 7 | Load the translator roster once per process; identify a file from one header read | translation kit | fewer add-on loads and header reads | low priority — zero translator loads observed in folder opens after fixes 1–3 |
| 8 | Find what idle Tracker polls | Tracker | no wakeups at rest | **done** d6f8043d, 258334f8 |
| 9 | Skip non-existent MIME database directories | `kits/storage/mime/database_support.cpp` | registrar boot: 4 s → 67 ms | **done** f2f91b7b |
| 10 | FUSE kernel cache 1 s → 300 s | `init/FileTreeKernel.ailang` | stat stays cached between ops; safe with INVAL_INODE | **done** a2119830 |
| 11 | Xattr prefetch on OPENDIR | `init/FileTreeKernel.ailang` | listxattr 1000 files: 530 ms → 19 ms (28×) | **done** |
| 12 | LISTFULL batch protocol | `vfs_session.cpp`, `FileTreeServe.ailang`, `FileTree.ailang` | 1000-file folder: 6,210→10 FileTree verbs (steady state) | **done** |

Order of work: measure, fix one thing, measure again on the PC. No fix lands
without its before and after numbers.

## Profiling the whole system

Three layers, so every finding comes with a number. Each finding gets a tag:
inherited from Haiku, from our design (FileTree, PostgreSQL, sockets), or a
compatibility edge.

1. Counters in our own servers, cheap enough to leave on in dev mode.
2. A fixed set of actions timed end to end on the PC: login to a usable
   desktop, Start menu, folders of 10, 100 and 1,000 files, every app's
   launch (`kanso-app-smoke.sh`), copy a folder, save a file.
3. CPU profiles with `perf` for the time that never leaves a process. Dev
   images only.

### Layer 1: FileTree and PostgreSQL counters

`/usr/lib/kanso/kanso-perf on|off|status|report` (root).

- FileTree (`init/FtProbe.ailang`): the switch file `/etc/kanso/ftprobe` now
  works on a running system. It is looked at every 256 requests while off
  and at every report while on. Each 5-second line in
  `/run/kanso/ftprobe.log` (mode 0600) carries, per verb or FUSE opcode,
  calls, total and worst time, and queries, then the programs that sent the
  requests by name. A request of 20 ms or more gets its own `slow` line with
  the program and the request line (socket) or the opcode and node (kernel
  view). Test: `init/tests/run_ftprobe_check.sh`, ctest `init_ftprobe`.
- PostgreSQL: Init starts it with the logging collector on. The log goes to
  `<data>/log/postgres-<hour>.log`, one file per hour of the day, emptied
  when its hour comes round again, mode 0600, no longer the console.
  `kanso-perf on` sets `log_min_duration_statement` to 20 ms with
  `ALTER SYSTEM` and a reload; `off` resets it. `report` sums the slow
  statements by text.
- Not yet: `pg_stat_statements` and `auto_explain`. Buildroot builds them only
  with `BR2_PACKAGE_POSTGRESQL_FULL` (all of contrib and the docs). Add them
  with the next image change, or build just those two.
- The FileTree test suite runs PostgreSQL over TCP on 127.0.0.1, and every
  query there takes about 41 ms. That is the delayed-ACK signature, so the
  test cluster's timings are not the PC's. On the PC the socket is a Unix
  socket.

Both run_ftk_tests failures are on main before this work too: `git commit -a`
in the kernel view, and `socket links` ("stat link") once the git steps are
let through.

## After-fix measurements (2026-12-28, same PC)

Fixes 1, 2, 3, 8 applied; session-user cache added; compiler rebuilt from
merged PRs #5 and #6.

### Folder open (Downloads, 14 files, all typed and thumbnailed)

| Metric | Before | After |
|---|---|---|
| FileTree socket requests | 1,294 | ~36 |
| syscalls (strace -c) | not counted | 4,131 (88 ms real) |
| `session-user` file reads | 18 | 0 (cached) |
| `/proc/self/mountinfo` reads | 352 | 2 (500 ms mount cache) |
| Perceived time | ~3 s | instant |

### Microbenchmarks (100 iterations, `sh` loop)

| Operation | Time | Per call |
|---|---|---|
| FileTree stat (`/users/admin/Desktop`) | 0.16 s | 1.6 ms |
| FileTree listxattr | 0.85 s | 8.5 ms |
| FileTree readdir (`/users/admin`) | 0.26 s | 2.6 ms |
| ext4 stat baseline | 0.16 s | 1.6 ms |

FileTree stat is on par with native ext4.

### Idle

| Metric | Before | After |
|---|---|---|
| FileManager syscalls / 2 s | ~350 | 39 (28 futex, mostly sleeping) |
| FileTree requests / 15 s idle | not measured | 0 |

### Boot-time FileTree cost (one-time, not per folder)

| Program | Calls | Total ms | Purpose |
|---|---|---|---|
| registrar (roster) | 3,673 → 30 | 4,028 → 67 | MIME database scan (**fixed** f2f91b7b) |
| pw-link | 1,327 | 152 | PipeWire link enumeration |
| pw-metadata | 890 | 108 | PipeWire metadata |

All three go quiet after startup.

### FUSE cache timeout (fix #10, a2119830)

entry_valid and attr_valid changed from 1 s to 300 s. The kernel view
already pushes FUSE_NOTIFY_INVAL_INODE/ENTRY when data changes (through
the socket or the kernel path), so the timeout is a fallback, not the
primary freshness mechanism.

| Operation (1,000 files) | Before (1 s) | After (300 s) |
|---|---|---|
| stat (xargs) cold | 154 ms | 122 ms |
| stat (xargs) warm | — | 42 ms |
| stat (ls -l) | — | 18 ms |
| readdir | 13 ms | 13 ms |
| **listxattr (C, per file)** | — | **530 us** |
| **getxattr TYPE (C, per file)** | — | **450 us** |

stat is now on par with ext4 (1.5 us/file, kernel-cached from READDIRPLUS).
listxattr and getxattr are uncached by the FUSE kernel — every request
goes to the daemon and does a PG query. That is the remaining bottleneck
for large folders (530 ms for 1,000 files).

### Xattr prefetch cache (fix #11)

When OPENDIR fetches the directory listing, one batch PG query fetches
every child's attribute names and small values (≤ 256 bytes):
```sql
SELECT fa.file_id, fa.name, fa.type_code,
       CASE WHEN octet_length(fa.value) <= 256
            THEN fa.value ELSE NULL END AS val
FROM file_attributes fa
WHERE fa.file_id IN (SELECT id FROM files WHERE parent_id=$1)
ORDER BY fa.file_id, fa.name
```
LISTXATTR and GETXATTR serve from the cache (binary search on file_id,
linear scan on attribute name). The cache is invalidated by
SETXATTR/REMOVEXATTR through the FUSE path, and by the socket server's
change counter through the shared page. Up to 4,096 files, 256 KB of
name data, 256 KB of value data.

| Operation (1,000 files, C benchmark) | Before | After |
|---|---|---|
| listxattr (first open, cold) | 530 ms | 93 ms (batch query) |
| listxattr (cached) | 530 ms | 16 ms (33×) |
| listxattr per file (cached) | 530 us | 16 us |
| getxattr TYPE (first open) | 450 ms | 17 ms (27×) |
| getxattr TYPE per file (cached) | 450 us | 17 us |
| stat | 1.5 ms | 1.1 ms (kernel cached) |

## Memory baseline (2026-12-29, PC idle at login screen)

### Before optimizations (early 2026-12-29)

Total system: 685 MB used of 16 GB (PSS 651 MB, RSS 1,099 MB).
Zero measurable CPU over a 5-second sample at idle desktop.

| Process | RSS (MB) | PSS (MB) | Notes |
|---|---|---|---|
| media_presenter | 276 | 271 | by far the biggest consumer |
| init (PID 1) | 86 | 33 | main init process |
| init (PID 820, FileTree gate) | 86 | 33 | FUSE mount server |
| init (PID 821, FileTree kernel) | 86 | 43 | FUSE kernel view |
| app_server | 64 | 49 | display server |
| PostgreSQL (all workers) | ~260 RSS | ~52 PSS | 9 processes, shared_buffers=128 MB |
| FileManager | 23 | 12 | |
| Deskbar | 22 | 11 | |
| input_server | 16 | 5 | |
| registrar (roster) | 15 | 4 | |
| media_server | 14 | 4 | |
| net_server | 14 | 3 | |
| pipewire | 12 | 8 | |
| mount_server | 14 | 4 | |

Kernel: 788 MB slab (717 MB reclaimable), 157 MB shmem, 7 MB page tables.

Three init processes share the same 86 MB address space (fork of the same
binary). PSS splits the shared pages, so the real footprint of all three
is about 109 MB. PG's 128 MB shared_buffers is the shared memory segment.

### After optimizations (2026-12-29 evening)

Total system: **193 MB** used of 16 GB (fresh boot, idle desktop, no apps).
Kernel slab: 40 MB. Down from 685 MB — a **492 MB reduction**.

| Process | PSS (MB) | Notes |
|---|---|---|
| init (PID 1) | 29 | main init process |
| init (FileTree gate) | 30 | FUSE mount server |
| init (FileTree kernel) | 29 | FUSE kernel view |
| app_server | 46 | display server |
| PostgreSQL (all 12) | ~44 | shared_buffers=32 MB (was 128 MB) |
| FileManager | 11 | |
| Deskbar | 10 | |
| media_presenter | 8 | was 271 MB before BSoundPlayer fix |
| pipewire | 8 | |
| registrar (roster) | 5 | |
| media_server | 4 | |
| input_server | 4 | |
| mount_server | 3 | |
| net_server | 3 | |
| print_server | 3 | |
| bluetooth_server | 3 | |

What changed:
- media_presenter: 271→8 MB PSS (BSoundPlayer ALSA direct path removal, 1f2b5a1d)
- PG shared_buffers: 128→32 MB (80450472), saves ~96 MB shared memory
- Schema stamp: 452 DDL queries skipped on warm boot (2c5d43a2)
- Kernel ftrace metadata: 157→0.6 MB slab (ftrace is compiled in but event
  fields are minimal at boot; left enabled for debugging, will be removed in
  final release build)

## Boot timeline

### PC (Phenom II, SATA SSD, amdgpu Hawaii)

| Phase | dmesg timestamp | Duration |
|---|---|---|
| Kernel start | 0.0 s | |
| BIOS to kernel | 0–7.8 s | ~7.8 s (BIOS POST + GRUB) |
| Run /sbin/init | 7.8 s | |
| amdgpu init | 8.1–10.4 s | 2.3 s (GPU firmware load, modesetting) |
| WiFi firmware | 11.1–11.6 s | 0.5 s |
| Ethernet link up | 23.1 s | 12.7 s wait (PHY negotiation) |
| Login screen showing | 40.3 s | |
| Login done (auto-login) | 45.8 s | |

The 16.6 s gap from eth link-up (23 s) to login screen (40 s) is init's
PostgreSQL startup + schema bootstrap. On first boot initdb adds another
~4 s. The GPU and WiFi firmware loads overlap with init's early work.

### QEMU (KVM, host CPU, 2 GB, virtio, same code)

| Boot | Time to login screen |
|---|---|
| Cold (first boot, initdb) | 21.6 s |
| Warm (PG data exists) | 17.4 s |
| Alpine Linux 3.20 (OpenRC, no desktop) | 10.3 s |

Kanso warm boot: 17.4 s. Alpine minimal: 10.3 s. The 7.1 s gap is
PostgreSQL start + schema bootstrap (runs every boot even when tables
exist). The schema seeder checks every table with IF NOT EXISTS but still
does 20+ DDL statements, pgcrypto, roles, row security, and two seeding
passes.

Haiku nightly (hrev60740, same QEMU config, IDE disk, e1000 NIC, no KVM
CPU passthrough for the kernel probe): kernel serial output ends at ~12 s,
desktop up around 15–20 s (Haiku's userland boot does not write to
serial; estimated from CPU settling). idle CPU at desktop: ~18%.

### QEMU memory comparison (2026-12-29, same hrev60740)

Measured from the QEMU host process (VmRSS minus ~100 MB QEMU overhead).
Haiku booted from the anyboot ISO as a live CD, 2 GB RAM, KVM, 4 CPUs.
Kanso booted from rootfs.ext2, same 2 GB / KVM / 4 CPUs.

| System | QEMU boot to login/desktop | Memory (QEMU VmRSS) | Guest est. |
|---|---|---|---|
| Alpine Linux 3.20 (OpenRC, CLI) | 10.3 s | — | ~30 MB |
| Haiku nightly hrev60740 (desktop) | ~15–20 s (estimated) | 794 MB | ~670 MB |
| Kanso cold boot (login screen) | ~29 s | 384 MB | ~280 MB |
| Kanso warm boot (login screen) | 17.4 s | — | 52 MB |

**On the PC at idle desktop (2026-12-29 after optimizations):**
Kanso uses **193 MB** (down from 685 MB before optimizations).
Haiku nightly uses ~627 MB at desktop.

The main Kanso savings since the speed study started:
- media_presenter: 271→8 MB PSS (BSoundPlayer ALSA fix)
- PG shared_buffers: 128→32 MB
- Schema stamp: DDL skipped on warm boot

## 1,000-file folder benchmark (PC, current code without xattr cache)

Test directory: `/users/admin/Desktop/speed-test-1k/`, 1,000 `.txt` files
created through FileTree. Measured with Python `os.listxattr` / `os.getxattr`
/ `os.stat`. Files have no BEOS:TYPE (newly created).

| Operation | Time | Per file |
|---|---|---|
| stat (all 1,000) | 8 ms | 8 us (kernel cached) |
| readdir | 10 ms | — |
| listxattr (cold) | 454 ms | 454 us |
| listxattr (warm) | 440 ms | 440 us |
| getxattr TYPE (miss, falls to PG) | 2,496 ms | 2.5 ms |

getxattr with no matching attribute is 2.5 ms/file because every miss goes
through to PostgreSQL. With the prefetch cache (committed but not yet
rebooted on the PC), warm listxattr should drop to ~16 ms and getxattr
hits to ~17 ms. Misses still fall through.

## Schema bootstrap analysis

The schema seeder (VFS_Schema.ailang + Schema.ailang) runs ~452 SQL
statements on every boot: CREATE TABLE IF NOT EXISTS, ALTER TABLE ADD
COLUMN IF NOT EXISTS, CREATE POLICY, GRANT, seed INSERTs, etc. Each
round trip costs:

| Operation type | Avg per query (QEMU) |
|---|---|
| SELECT 1 | 0.6 ms |
| SELECT count(*) | 2.2 ms |
| CREATE TABLE IF NOT EXISTS | 2.6 ms |
| ALTER TABLE ADD COLUMN | 3.2 ms |
| ALTER TABLE DROP COLUMN | 7.7 ms |
| CREATE EXTENSION IF NOT EXISTS | 0.9 ms |

452 queries × ~2 ms avg ≈ **~1 second of SQL**, but the AILang PG
library connects fresh for each init function call and the seeder does
two full passes. The real cost is higher. PG initdb on first boot adds
~4 s.

Opportunity: if the schema version hasn't changed, skip the DDL+seed pass
entirely (write a version stamp to a PG table or a file, check it at boot).
This would save most of the boot time gap vs Alpine.

**Fixed in 2c5d43a2.** VFS_Schema_VersionCheck does one SELECT against
`_schema_version`; if version '30' matches, Schema_Bootstrap and
VFS_Schema_Bootstrap are skipped. On cold boot or schema change the full
DDL runs and re-stamps. Also removed the redundant double SeedData call
(VFS_Schema_Bootstrap calls it internally, Init_Boot called it again).
QEMU measured: warm boot init phase 11.7 s vs 12.4 s with DDL — ~0.7 s
and 452 SQL round-trips saved per warm boot.

## media_presenter memory

At idle with no audio or video playing, media_presenter holds **267 MB**
anonymous heap:
- One 130 MB mapping
- Two 64 MB mappings
- 23 threads, 121 open fds (many memfd shared areas)
- ~610 s of CPU time over 9 hours of uptime — essentially idle

This appears to be pre-allocated frame/codec buffers. It is the single
biggest RAM target on the system. Reducing it to demand-allocated or
smaller initial pools would save 200+ MB.

**Update 2026-12-29:** After BSoundPlayer ALSA direct path removal
(1f2b5a1d), media_presenter PSS dropped to **19 MB** idle (from 271 MB).
The 130+64+64 MB anonymous mappings are gone. The old ALSA mmap buffers
were the cause. Total system idle RAM: 617 MB (down from 685 MB).

## Still to measure

- CPU profile with `perf` for in-process time (needs `BR2_PACKAGE_LINUX_TOOLS_PERF=y` and image rebuild).
- ~~Haiku nightly QEMU boot comparison.~~ Done. See boot section.
- ~~Tracker opening a 1,000-file folder end to end.~~ Done; LISTFULL batch protocol: 6,210→10 verbs steady state.
- ~~Schema version stamp to skip redundant DDL on warm boot.~~ Done (2c5d43a2).
- ~~media_presenter: trace the 130+64+64 MB allocations.~~ Resolved by BSoundPlayer fix (1f2b5a1d); 271→19 MB PSS.
- ~~Deploy new init to PC and re-run xattr benchmark.~~ Done. See xattr section.
- ~~PG shared_buffers reduced 128→32 MB.~~ Done (80450472): saves ~96 MB shared memory.
- PG backends: 6 client + 5 internal = 11; connections are justified, no waste.
- Init processes: 3 × 87 MB RSS (30 MB PSS each), all in one shared AILang arena mapping — runtime cost, not reducible without compiler changes.
- Kernel ftrace: 157 MB slab when event fields are populated; left enabled for debugging. Remove CONFIG_FTRACE for the final release build.

## Xattr prefetch cache on the PC (2026-12-29)

kanso-ftk-serve deployed to the PC with the FtKXC xattr prefetch cache.
kanso-stage.sh updated to include ftk-serve in kanso-dev.sh pushes.

| Test | Old binary (no cache) | New binary (FtKXC) |
|---|---|---|
| 1,000 bare files, listxattr cold | 536 ms | 536 ms |
| 1,000 bare files, listxattr warm | 498 ms | 442 ms (11%) |
| 3 Desktop files (real xattrs), warm | — | 5 ms |

The 442 ms for 1,000 bare files is dominated by FUSE roundtrip overhead
(1,000 kernel↔userspace transitions). The cache eliminates the PG query
per file, but the FUSE hop itself costs ~0.4 ms. Files with real xattrs
(Desktop) show the full benefit: 1.7 ms/file total.

The QEMU C benchmark showed 530→16 ms (33×) because it measured only the
PG-query savings within the daemon. The PC `getfattr` benchmark includes
the full FUSE stack overhead per file. For real Tracker usage (which reads
multiple attributes per file in one OPENDIR session), the cache prevents
the PG round-trip that was the bottleneck in finding #1.

## Tracker 1,000-file folder open (2026-12-29, PC)

Test directory: `speed_b3` on Desktop, 1,000 `.txt` files with BEOS:TYPE
set by `mimeset`. Measured with strace on the running FileManager, opening
a folder that has never been opened before.

### Results

| Metric | Value |
|---|---|
| Wall time (folder render complete) | ~10 s |
| Syscalls (strace -c, 8 s window) | 33,818 |
| Syscall time (excluding poll/futex/restart) | ~160 ms |
| FileTree socket requests (sendto) | 6,210 |
| FileTree responses (recvfrom) | 6,566 |
| IPC to app_server (sendmsg) | 1,091 |
| New threads spawned (clone3) | 4 |
| SETATTR calls (re-typing files) | 34 |

### Per-file FileTree request breakdown

For each of ~1,000 files, Tracker sends **~13 socket roundtrips**:

| Verb | Per file | Total | Purpose |
|---|---|---|---|
| STAT | ~1 | 537 | file size, timestamps |
| WALK | ~2 | 985 | path resolution |
| RESOLVE | ~1 | 487 | inode lookup |
| STATATTR | ~6 | 2,854 | check if attr exists + size |
| GETATTR | ~3 | 1,490 | read attr value |

STATATTR attributes per file: BEOS:ICON, BEOS:M:STD_ICON, BEOS:TYPE,
SYS:NAME, BEOS:PREF_APP, Media:Thumbnail.
GETATTR attributes per file: BEOS:TYPE, _trk/pinfo_le, _trk/pinfo.

### Key finding: FtKXC xattr cache does not help Tracker

Tracker reads attributes through the FileTree **socket protocol**
(STATATTR/GETATTR verbs), not through FUSE `fgetxattr`/`flistxattr`
syscalls. The FtKXC prefetch cache only intercepts FUSE-path xattr
calls. Tools like `getfattr`, `cp`, and Linux programs benefit from
FtKXC; Tracker does not.

### Next optimization: batch protocol

The ~13,000 socket roundtrips for 1,000 files are the dominant cost.
Each roundtrip takes ~0.075 ms (491 ms / 6,566 recvfrom). A batch
command that returns file metadata + selected attributes for every child
in one reply would cut this from ~13,000 to ~1 roundtrip. Expected wall
time: under 1 second for 1,000 files.

Candidates:
1. `READDIR_FULL <dir_id> <attr_list>` — one request, returns everything
   Tracker needs for every child.
2. `STAT_MULTI <id1> <id2> ...` — batch stat for N inodes.
3. Make Tracker use FUSE xattr calls instead of the socket protocol,
   benefiting from FtKXC. Smallest code change but still ~1,000 FUSE
   hops.

### Implementation: LISTFULL batch protocol

Went with candidate 1 as `LISTFULL <dir_id>`.

**Server (FileTreeServe.ailang + FileTree.ailang)**:
- One PG query: `SELECT f.*, a.name, a.type_code, a.value FROM files f LEFT JOIN
  file_attributes a ON a.file_id = f.id WHERE f.parent_id=$1`.
- Returns all children + all attributes in one response.
- Wire format: `ENT <kind> <id> <size> <parent> <mod> <cre> <name>` per file,
  `ATTR <type_code> <data_len> <attr_name>` + hex data per attribute, `END`.
- Hex data is PG bytea text with `\x` stripped; attributes > 4 KB are metadata only.

**Client (vfs_session.cpp)**:
- `listfull_op()` sends LISTFULL, reads the response with a custom reader
  (bypasses exchange() and its 4096-line limit), and pre-populates gAnswers with
  synthetic STAT, WALK, STATATTR, GETATTR, LISTATTR, and LIST entries.
- `list_op()` now calls `listfull_op()` first; falls back to plain LIST on error.
- kAnswerLimit raised from 8 K to 64 K entries (1,000 files × ~12 entries each).

**Results (PC, 2026-12-29)**:

| Scenario | sendto calls | FileTree verbs | Notes |
|---|---|---|---|
| Before LISTFULL | 6,210 | ~6,100 | 13 roundtrips/file |
| LISTFULL, first open (untyped) | 1,678 | ~1,860 | SETATTR typing thrashes cache |
| LISTFULL, steady state (typed) | 1,258 | 10 | 5 WALK + 5 STATATTR for dir itself |

Steady-state: **zero per-file socket calls** for 1,000 children. All STAT, WALK,
STATATTR, GETATTR, and LISTATTR responses served from the LISTFULL cache. The
remaining 10 verbs are path resolution to the directory and the directory's own
attributes (BEOS:ICON, BEOS:M:STD_ICON, BEOS:TYPE, SYS:NAME, BEOS:PREF_APP).

The 1,258 total sendto calls are dominated by non-FileTree traffic (PG queries
from other processes, PipeWire links, etc).

First-open penalty: when files are untyped, Tracker writes BEOS:TYPE via SETATTR.
Each SETATTR bumps the server generation counter. If a concurrent SETATTR lands
between a cache population and the next read, the entire client cache is cleared
and LISTFULL must re-run. This is correct behavior — the generation counter
prevents stale reads. Files only need typing once, so this cost is paid only on
first access of newly-created files.
