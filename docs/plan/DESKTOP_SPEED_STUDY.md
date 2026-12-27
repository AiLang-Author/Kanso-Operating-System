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
| 1 | Attribute policy with `EXISTS` | `vfs/Schema.ailang` (done, not committed) | `listxattr` from up to 820 ms to under 1 ms per file |
| 2 | One kept connection per thread, buffered reads, no global lock across the round trip | `libkanso/fs/vfs_session.cpp` | most of the 1,173 dials and 25,000 reads go away |
| 3 | Clear only the answers about the node that changed, not all of them | `vfs_session.cpp` plus FileTree's change notice | stops the re-asks after each thumbnail write |
| 4 | Type untyped files in the background when Tracker first shows them, then make the thumbnail | `kits/tracker/Model.cpp` | thumbnails for downloaded and copied images |
| 5 | One `mimeset` pass over each home after an update or restore | update helper | old untyped files get types once |
| 6 | Cache `dev_t` to volume | libkanso `fs_stat_dev` / `BVolume` | 350 mount scans per folder open go away |
| 7 | Load the translator roster once per process; identify a file from one header read | translation kit | fewer add-on loads and header reads |
| 8 | Find what idle Tracker polls | Tracker | no wakeups at rest |

Order of work: measure, fix one thing, measure again on the PC. No fix lands
without its before and after numbers.

## Still to measure

- Where Tracker's own time goes inside the 3 s: draw, icon decode, layout.
  That needs a CPU profile. `perf` is not on the image; it can be added to a dev
  image only.
- The desktop at login, the Start menu open, app launch, a 1,000-file folder.
- The same runs again after fixes 1 and 2.
