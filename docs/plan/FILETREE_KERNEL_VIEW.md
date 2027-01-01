# FileTree's kernel view: Linux programs reach documents through FileTree

Status: K1, K2, and K3 are built. K4 is recorded as in under Phases.
K5 is not.
Kernel option: `CONFIG_FUSE_FS=y` in `linux-sandbox.fragment`.

> **DEV MODE BYPASSES FILETREE.** When the kernel command line has
> `kanso.dev` (the QEMU dev loop's `run-qemu.sh` passes it; firmware boots
> and real PCs do not), or the admin account ran `kanso-dev on` (it takes
> the account's password, like sudo; `kanso-accounts`, as root, keeps the
> marker `/data/kanso/dev/<name>` until `kanso-dev off`), `kanso-home-setup` links each dot entry of
> `/data/users/<name>` (`.claude`, `.grok`, `.cache`, `.local/bin`,
> `.local/state`, ...) from `/users/<name>`. What is behind those links is
> plain ext4 with Unix permissions: no catalog row, no row security, no
> change notices, no FileTree gate. It exists so the CLI agents keep
> their state and executables while FileTree is built. It is announced on
> the console at every session start ("DEV MODE (kanso.dev)" or "DEV MODE
> (kanso-dev on)"). Without either, no such link is made and the ones a
> dev boot left are removed; agent state then lives in FileTree like any
> document (noexec). Do not ship an image whose boot passes `kanso.dev`.
> The password switch is deliberate, not a wall: the account owns
> `/data/users/<name>` and could link it by hand. It keeps a program or
> an agent from turning dev mode on without the person.

## The rule

Every access to a document goes through FileTree. That includes bash, git,
python, editors, Claude Code and Grok, which call the kernel's `open()`
and know nothing of FileTree.

- FileTree's own permission gate (`FT_Gate`) decides every operation, the
  same gate Kanso apps pass through `\0kanso/filetree`.
- Blob files stay `root:root 0600` in `/data/blobs`. No account can open
  one directly, so FileTree is the only way to a document.
- Documents stay as they are now: the bytes are a blob file named by UUID,
  and FileTree's `files` row holds the name, parent, owner, size and blob
  UUID. Attributes stay in `file_attributes`.

## Why the kernel's FUSE driver, and nothing else

The kernel decides where a path goes. For `/users/...` to reach FileTree,
something in the kernel must hand the call to it. The FUSE driver
(`fs/fuse`, mainline Linux) is the interface built for that.

Kanso uses only the kernel half:

- **No libfuse.** FileTree reads and answers `/dev/fuse` itself. The
  protocol is fixed binary messages (`fuse_in_header` + opcode body, reply
  `fuse_out_header` + body).
- **No fusermount, and no setuid helper.** Init, as root, opens
  `/dev/fuse` and calls `mount()`. No account can mount anything.
- **No new service.** It is FileTree, started by Init, answering a second
  front door.

Two other ways were weighed and set aside:

- **Seccomp user notification**, where FileTree answers trapped syscalls and
  injects file descriptors. FileTree would have to fake every path syscall
  (`stat`, `access`, `mkdir`, `rename`, `getdents`, ...) and read path
  arguments out of the caller's memory while the caller can change them.
  That is a larger and more fragile surface than FUSE.
- **A preload library.** Static binaries (Grok) and raw syscalls go around
  it, so it is not a boundary.

## Shape

```
bash, git, grok ── open("/users/admin/Desktop/a.md") ──> kernel FUSE driver
                                                          │ /dev/fuse
                                                          ▼
Init ── forks ──> kanso-filetree-fuse (AILang, FileTree library linked in)
                     │  FT_Gate on every request, caller uid from fuse_in_header
                     ├── PostgreSQL: files, file_attributes (session role)
                     └── /data/blobs/<uuid>.blob  (pread/pwrite at offset)
```

### Who runs it

- A **child of Init**, not PID 1's loop. PID 1 stays out of request
  handling; a stuck or crashed server cannot stall Init.
- Written in **AILang**, reusing the FileTree library (`src/kanso/vfs/`)
  in-process with its own PostgreSQL connection as the session role. It
  does not go through the text socket, so its limits do not apply here
  (one request per connection, 1 MiB per blob, 4096 entries per listing).
- Runs as root with only what it needs: no_new_privs, a seccomp
  allowlist, capabilities dropped to what `/data/blobs` access needs.
  It opens nothing under `/users` itself.

### Mounting

- Init opens `/dev/fuse` and mounts `fuse` at `/users` and `/shared` with
  `fd=N,rootmode=40000,user_id=0,group_id=0,allow_other`.
- `default_permissions` is **off**: the kernel's mode bits do not decide;
  FileTree decides on every request. `allow_other` lets the signed-in
  account's processes reach a mount that root made.
- **Init keeps a duplicate of the `/dev/fuse` descriptor.** If the server
  dies, Init starts a new child on the same descriptor and the mount
  carries on. Requests in flight fail with `EIO`; the mount does not turn
  into `ENOTCONN`.
- Init itself never touches `/users`. `Init_OwnHome` and every other Init
  path work on `/data`. A request from Init to its own FUSE mount with a
  dead server would hang PID 1.

### Who is asking

`fuse_in_header` carries the caller's `uid`, `gid` and `pid`. For each
request:

1. `FtGate_Who` (`init/FileTreeGate.ailang`) decides who is asking. It is
   the only door check, and the socket calls the same function: `uid` 0
   or the signed-in account, from Init's mount namespace
   (`/proc/<pid>/ns/mnt`). Another uid, no pid, or a namespace that
   cannot be read is refused. Root or the account from another namespace
   is a jail: the socket refuses it; the kernel view answers it inside
   the jail's share only (`FtK_InScope`). Do not add a second door check
   anywhere: change this one.
2. A jailed process sees no `/users` unless its jail grants a path, and
   then through the cloned share mount kanso-jaild attaches.
3. `FT_Gate(conn, id, "read" | "write")` decides, as for Kanso apps.

A denied lookup answers `ENOENT` where FileTree hides the node (sandbox
rule: hidden and missing take the same path), otherwise `EACCES`.

## Operation map

| FUSE opcode | FileTree | Notes |
|---|---|---|
| `INIT` | — | Negotiate protocol 7.x (minor at most 31), `max_write` 128 KiB, `FUSE_ASYNC_READ`, `FUSE_BIG_WRITES`. |
| `LOOKUP` | `FileTree_Resolve` (one component) | Node id = `files.id`. Entry and attribute timeouts 1 s. |
| `FORGET`, `BATCH_FORGET` | — | No per-node state beyond the open table. |
| `GETATTR` | `FileTree_GetInfo` | Mode from `permissions`, owner from `owner`, size `blob_size`, times `created_at`/`modified_at`. |
| `SETATTR` | new `FileTree_Truncate`, times, mode | Size change truncates the blob. `chown` is refused. |
| `READDIR`, `READDIRPLUS` | `FileTree_ListDir` with an offset | No 4096 cap: the offset pages through children. |
| `OPEN`, `CREATE` | `FT_Gate` + `FileTree_CreateFile` | Gate checked at open; the handle remembers read/write. |
| `READ` | new `FileTree_ReadAt` | `pread` on the blob at the offset. Today's READ reads the whole prefix. |
| `WRITE` | new `FileTree_WriteAt` | `pwrite` at the offset, `blob_size` updated. Today's WRITE replaces the whole blob. |
| `FLUSH`, `FSYNC`, `RELEASE` | `fsync` the blob | `modified_at` set on release after a write. |
| `MKDIR`, `RMDIR` | `FileTree_CreateDir`, `FileTree_Delete` | `RMDIR` refuses a non-empty folder. |
| `UNLINK` | `FileTree_Delete` | Blob removed with the row. |
| `RENAME`, `RENAME2` | `FileTree_Move` | Replacing an existing name: see below. `RENAME_EXCHANGE` is refused. |
| `GETXATTR`, `SETXATTR`, `LISTXATTR`, `REMOVEXATTR` | `FileTree_GetAttr` ... | `user.kanso.<name>` is the Kanso attribute `<name>` with the ext4 encoding (`FILESYSTEM_LAYOUT.md`: name mangling, a native-endian type code before the bytes), so `cp --preserve=xattr` and `rsync -X` carry attributes both ways. Any other `user.*` name is stored under its own name as `B_RAW_TYPE`. Other namespaces: `EOPNOTSUPP`. |
| `STATFS` | — | Totals of the volume holding `/data/blobs`. |
| `SYMLINK`, `READLINK` | `FileTree_CreateLink`, `FileTree_ReadLink` | A link is a row: `type 'symlink'`, the target in `link_target`, no blob. FileTree never follows it; the kernel does, as the caller. |
| `LINK`, `MKNOD` | refused | No hard links, no device nodes. |

### Save by rename

Editors and git save by writing a temporary file and renaming it over the
original. `rename(tmp, a.md)` replaces the node `a.md`. FileTree:

1. copies the replaced node's attributes to the new node
   (`FileTree_CopyAttrs`), so a Linux editor does not strip a document's
   Kanso attributes;
2. deletes the replaced node and its blob;
3. moves the new node into place.

All three run in one transaction.

### Keeping views in step

Kanso apps change documents through the socket; Linux programs through the
mount. Both go through FileTree, so FileTree knows every change. After a
socket-side change it sends `FUSE_NOTIFY_INVAL_ENTRY` / `INVAL_INODE` for
the affected node, so the kernel's caches drop stale names and pages.

Kanso apps keep answers too. `/run/kanso/filetree.gen` is one page,
root-owned, group the signed-in account, mode 0640: u64 slot 0 counts the
socket server's changes, slot 1 the kernel view's. A request that may
change the tree bumps its server's slot before the reply leaves. libkanso
keeps the answers to read-only requests (RESOLVE, WALK, STAT, STATATTR,
READLINK, GETATTR, LIST, LISTATTR, misses included) while both slots
read as they did when it asked, and drops them after any change of its
own. Every first answer is the server's, under the same peer checks;
the counter tells a reader only that something changed. A Deskbar
Applications menu asked the socket about 2100 times per open without
this, most of it the same Trash and MIME-folder lookups per item.

## Homes

- Today Terminal gives Linux programs `HOME=/data/users/<name>`: an
  interim folder outside FileTree.
- With the mount, `HOME` becomes `/users/<name>`, the same home Tracker
  shows. Files in `/data/users/<name>` move into FileTree once, at first
  boot with the mount.
- Every account has a private folder set in its home and the machine a
  shared one in `/shared`: Documents, Downloads, Music, Pictures, Videos
  (the home adds Desktop and Projects). The schema bootstrap tops up
  homes made before a folder joined the set.
- Downloads is one folder, `/users/<name>/Downloads`. The browser jail's
  grant names it, and kanso-jaild binds it into the jail from a
  descriptor opened in Init's mount namespace. The server answers a
  caller from another mount namespace (uid 0 or the account) only for
  that folder's subtree (`FtK_InScope`), plus STATFS. The old
  `/data/users/<name>/Downloads` and its noexec bind are gone; its files
  move in like the rest. The mount gets `noexec,nosuid,nodev`: documents
  are not programs.
- Per-account tool installs (`~/.local/bin`, Grok's and Claude's own
  folders) need exec. In dev mode only (see the top of this note) they
  live in `/data/users/<name>/.local`, outside the document tree and
  outside FileTree's checks. Without dev mode there is no per-account
  exec: tools are system-installed.

## Agents and the rest of the filesystem

The mount makes documents reachable only through FileTree. Claude Code and
Grok stay unjailed (decided 2026-12-13): they are trusted development
tools and reach whatever else their uid can, such as `/tmp`, the system
files and, in dev mode only, `/data/users/<name>/.local`. Their documents go through
FileTree like everyone's. A jailed agent view (the jail's mount namespace
with the document mount granted) is outside phases K1–K5.

## Phases

| Phase | Delivers | Done when |
|---|---|---|
| K1 | Kernel option; Init opens `/dev/fuse`, mounts `/users` and `/shared`, forks the server; `INIT`, `LOOKUP`, `GETATTR`, `READDIR`, `OPEN`, `READ`, `RELEASE`, `STATFS`. | `ls`, `cat`, `less`, `grep -r` in `/users/<name>` and `/shared` show what Tracker shows; files over 1 MiB read whole. |
| K2 | Writes: `CREATE`, `WRITE`, `SETATTR` (size, times), `MKDIR`, `UNLINK`, `RMDIR`, `RENAME`, `FSYNC`, `FLUSH`; `FileTree_ReadAt` / `WriteAt` / `Truncate`. | `vim` and `nano` save, `git init && git commit` work in `/users/<name>`; a file saved in vim keeps its Kanso attributes. |
| K3 | xattrs to `file_attributes`; symlinks. | `setfattr -n user.x` shows in Tracker's attributes and the reverse. |
| K4 | Invalidation notifications; server restart on the kept descriptor; `HOME=/users/<name>`; move of `/data/users/<name>` documents. | A file saved in StyledEdit shows in `cat` at once; killing the server loses no mount. |
| K5 | Hostile tests in the `kanso-jailprobe` style. | Results below, each DENIED or REACHED as stated. |

Status (2026-12-14): K1, K2 and K3 are in; K4 is in, tested on the host and
the guest. K4: socket changes reach the mount as
notices (`FileTreeNotice.ailang`: PID 1 writes records to a non-blocking
pipe; a notifier process Init forks and restarts writes
`FUSE_NOTIFY_INVAL_INODE` / `INVAL_ENTRY`, since that write can wait on a
folder lock the server must first release). Folders list `.` and `..` and
report a link count of 1. Terminal's `HOME` is `/users/<name>` when the
view answers. `kanso-home-setup`, run by Init as the account, links each
dot entry of `/data/users/<name>` from the home (DEV MODE only,
`kanso.dev` or `kanso-dev on`; otherwise it removes such links) and moves documents in
once (originals kept in `.moved-to-filetree/<time>`), Downloads too.
In DEV MODE only Desktop, Documents, Downloads, Music, Pictures and Videos
move; any other entry stays and is linked from the home, and its name in
`.kept-on-data` keeps it there after `kanso-dev off`.
`.local` and `.local/share` are folders
of the home with links inside, so the trash (`.local/share/Trash`) holds
trashed documents in FileTree. A program that later makes a new folder
under `~/.local` makes it in FileTree (noexec): run kanso-home-setup's
rule by hand, or install it in `/data/users/<name>/.local`.

K1, K2 and K3: `init_ftk` (host, fusermount3) checks
reads, writes, a 3 MB copy, a write in the middle, chmod, touch, rename,
rm, rmdir, refused links and chown, save by rename keeping a Kanso
attribute, vim, git init/commit/fsck, symlinks, xattrs both ways
(including `cp --preserve=xattr` from a host file), and that no blob is
left behind. Kanso apps see the same links through the FileTree socket,
not the mount: STAT and LIST say `link`, `WALK` stops at the first link a
path passes through and gives its target, libkanso splices the target in
and walks again (40 links at most, then ELOOP), and `READLINK` and
`SYMLINK` read and make them. A link out of FileTree leads to a kernel
path. `init_ftk` checks the socket side against the mount; the
`VfsSession` tests check libkanso. On
the guest Init mounts both views and restarts a server that dies.
`files` has no unique index on `(parent_id, name)`: the view checks a name
is free before it creates or moves, but a Kanso app saving the same name at
the same moment can still make a second row.

### K5 probe results expected

- Open `/data/blobs/<uuid>.blob` as the account: **DENIED**.
- Read another account's `/users/<other>`: **DENIED**.
- A jailed process opens `/users/<name>` without a grant: **DENIED**.
- A name with `/`, `..`, NUL or over 255 bytes in `CREATE`/`RENAME`:
  **DENIED** (`EINVAL`).
- `LINK`, `MKNOD`, `chown`: **DENIED**.
- Read and write the account's own document: **REACHED** (positive test).

## The new attack surface, and how it is held

- The kernel formats every `/dev/fuse` message, but names and data inside
  them come from the caller. Every length is checked against the message
  size before use; names follow `FtSrv_Plain` (no `/`, no NUL, at most
  255 bytes).
- FileTree performs every write the socket still carries. A document past
  1 MiB is not copied through FileTree: `OPENFD` runs the gate and hands
  the peer the blob fd. The kernel view does not do that yet.
- The server holds one PostgreSQL connection as the session role; row
  security applies as for the socket.
- A crash in the server costs requests in flight, not the mount or Init.

## Decided

- `/shared` mounts in K1, with `/users`.
- Claude Code and Grok stay unjailed (see "Agents").

## Open question

- Large-file throughput on this mount. FUSE passthrough
  (`FOPEN_PASSTHROUGH`: FileTree registers the blob fd and the kernel
  does the I/O on it) is in Linux 6.9 and later. This image's kernel is
  6.6.18 (`kanso_qemu_x86_64_defconfig`). Using passthrough means bumping
  that kernel. The kernel version stays 6.6.18 until that decision is
  made. Until then, bash, git, and editors still copy every byte through
  the FUSE daemon. Kanso apps past 1 MiB do not: they use `OPENFD` on
  the socket (see below).

## Blob fd (the socket, not this mount)

FileTree is a gatekeeper. A document's bytes are
`/data/blobs/<uuid>.blob` on ext4. Postgres holds the row. File bytes
do not go through FileTree, and they do not go into Postgres.

`OPENFD <id> r|rw` on `\0kanso/filetree` runs `FT_Gate` for that peer
and mode, the same gate `READ` and `WRITE` use. On yes, FileTree opens
the blob read-only or read-write and sends the fd with `SCM_RIGHTS`
beside `OK`. On no, the reply is `ERR` and there is no fd. The fd is
the permission. FileTree does not see the bytes after that.

Revoking a grant stops the next `OPENFD`. It does not take back an fd
the app already holds: that fd keeps working until the app closes it.
Unix open files work the same way, and so does an open on this mount
unless FileTree re-checks every read. This is a known limit, not a way
around `FT_Gate`.

`CLOSED <id>` is the writer dropping that fd. FileTree fstats the blob,
stores that size and `modified_at`, and bumps the change counter. It
does not trust a size the client sends.

Files at or under 1 MiB stay on `READ` and `WRITE`. `/sandboxes` stays
on the socket at every size. Whether small documents should also use
`OPENFD` is not decided. The kernel view in this document is unchanged
by `OPENFD`.
