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

## Still to measure

- Boot to usable desktop: 32 s from init to login screen (partly GPU driver).
  Where the time goes inside init's startup sequence.
- A 1,000-file folder open in Tracker (xattr cache measured in C benchmark).
- CPU profile with `perf` for in-process time (needs a dev image change).
