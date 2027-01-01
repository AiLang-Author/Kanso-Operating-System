# VFS — Kanso metadata, the xattr boot path, and the unfinished UUID disk

**Status** (checked 2026-12-08): The boot path stores Kanso attributes as ext4 user xattrs. The long-term disk is the UUID filesystem in `FileTree.ailang`. That filesystem is not finished. This document records the shortcomings and the work still required. It does not change the KansoPorts plan and it does not port apps.

**Related**: `FileTree.ailang`, `UUIDStore.ailang`, `Schema.ailang`, `TestFileTree.ailang`, `docs/aos/SANDBOX_JAIL.md`, `docs/aos/phase1-rls-pgcrypto-login.md`, `docs/aos/phase2-luks-secure-boot.md`. On the Kanso tree: `docs/plan/FILESYSTEM_LAYOUT.md` (Attributes), `src/kanso/libs/libkanso/fs/volume.cpp`, `src/kanso/libs/libkanso/fs/fs_attr.cpp`, `src/kanso/libs/libkanso/fs/query_scan.cpp`, `src/kanso/libs/libkanso/fs/index_query.cpp`, `scripts/kanso-bootattrs.sh`. The ports plan stays `Kanso/docs/plan/lanes/G34-PORTS-kansoports-hpkg-vfs.md`.

---

## The problem is Kanso file metadata

Mail, Tracker, the MIME database, and Deskbar directory icons store typed attributes on files and then query them. On Kanso those attributes live in BFS, BFS indexes them, and `fs_create_index` is how a volume grows an index. A copy keeps the attributes. A symlink can carry `BEOS:TYPE`.

Kanso has no BFS. The boot path below is what the apps being ported use today. It cannot hold this metadata. The UUID filesystem is the disk that can. It is not built far enough to take the job.

---

## Boot path: one user xattr per attribute

`fs_attr_xattr.h` and `FILESYSTEM_LAYOUT.md` define the format. Each Kanso attribute is one Linux extended attribute.

- The name starts with `user.kanso.` (11 bytes). Listing ignores every other prefix.
- After the prefix, `/` becomes the two characters `%\` and `%` becomes `%%`.
- The whole name, prefix included, must fit in 255 bytes (`kXattrNameMax`, Linux `XATTR_NAME_MAX`). A longer name is `ENAMETOOLONG` / `B_NAME_TOO_LONG`. Mangling makes the Kanso name that fits shorter than 244 bytes.
- The value is a native-endian `uint32` type code (`AttributeHeader` in `fs_attr.cpp`) and then the payload. `fs_read_attr` returns the payload. `fs_stat_attr` reports the payload size and the stored type.
- libkanso's own payload cap is `kMaxAttributeLength` (10240 × 4). ext4's cap is smaller. The attributes of one file share one filesystem block, about 4 KiB on this disk, headers included. The filesystem error is returned unchanged. The sidecar files in Kanso task FS-002 are not implemented.

`volume.cpp` sets `B_FS_HAS_ATTR` on ext4 (and the other filesystems in `has_user_xattr`). That flag means the xattr calls work. It does not mean an attribute of any size works.

### No index, so a query walks the disk

`fs_create_index`, `fs_remove_index`, and `fs_stat_index` return `B_UNSUPPORTED` (`index_query.cpp`). `fs_open_index_dir` fails the same way. There is no on-disk index.

`_kern_open_query` still returns a descriptor. `query_scan.cpp` walks the directory tree and reads typed xattrs. The walk starts on the first read. Nothing is pushed when a file changes; `index_query.cpp` says live updates are not delivered.

`volume.cpp` sets `B_FS_HAS_QUERY` on the same filesystems that have user xattrs. The comment there is the contract Mail and Tracker use: `KnowsQuery()` is true, so they call `_kern_open_query`, and the call scans the disk. The roster does not. `fs_stat_index` of `BEOS:APP_SIG` fails, and `query_for_app` skips a volume with no index, so launching an app does not scan (`docs/plan/API_DIFFERENCES.md`).

The flag in `volume.cpp` is what Mail and Tracker see. FS-007 (a B+tree or a SQLite scan replacement on the ext4 volume) is a boot-path task. It does not finish the UUID disk.

### cp and tar drop the attributes

The guest `cp` and `tar` are BusyBox 1.36.1. That config has no xattr option for either tool (`FEATURE_CP_LONG_OPTIONS` is off; there is no `FEATURE_TAR_XATTR` or `FEATURE_CP_XATTR`).

The dev loop drops them before the guest sees the file. `scripts/kanso-dev.sh` packs the push with `tar -cf` / `tar -xf` and no `--xattrs`, and its `rsync -a` has no `-X`. `scripts/kanso-bootattrs.sh` states the consequence: xattrs do not survive the staging copy, buildroot's rsync, or that tar. Init rewrites the MIME database and the Deskbar directory attributes from compiled resources at boot. A file a user copied has no such rewrite.

### A symlink cannot hold an attribute

`fs_attr.cpp` pretends a `BEOS:TYPE` write on a symlink succeeded when `lsetxattr` fails, and stores nothing. Every other name on a symlink fails. `FILESYSTEM_LAYOUT.md` records the same rule. Kanso uses `BEOS:TYPE` on symlinks (the Deskbar menu is symlinks). On this boot path that type is a lie told to the caller.

---

## The UUID filesystem is the long-term disk, and it is not finished

`FileTree.ailang` maps a path to a row in `files` plus a blob at `/data/blobs/{uuid}.blob` (`UUIDStore.ailang` builds that path). `FileTree_CreateFile` generates the uuid, writes the blob, then inserts the row. `FileTree_ReadFile` reads `blob_uuid` and then the blob.

The functions that exist are `FileTree_Resolve`, `FileTree_ListDir`, `FileTree_CreateDir`, `FileTree_CreateFile`, `FileTree_ReadFile`, `FileTree_GetInfo`, `FileTree_Delete`, `FileTree_Move`, `FileTree_UpdateFile`, and `FileTree_ResolveMkdir`. The only caller is `TestFileTree.ailang`. The display server does not open the tree. The jails do not open the tree. `CODE_STATUS.md` says the same.

`Schema.ailang` creates `files` with `parent_id`, `name`, `type`, `blob_uuid`, `blob_size`, `permissions` (default 420), `owner` (default `root`), `grp`, `created_at`, `modified_at`, `link_target`, and `metadata`. The `metadata` column is text. Nothing in `FileTree.ailang` writes it. `FileTree_GetInfo` does not select it. It is not an attribute store.

`Schema.ailang` also creates `packages` (name, version, `binary_path`, installed, `depends_on`), `applets` (package, name, path), and `sandboxes` (id, package, `root_path`, kind). The comments on `applets` and `sandboxes` say these are catalogs of what exists. Capabilities join later as `(principal, object, verb)`. Those comments are the rule. The table is not created.

Absent, as of this tree:

- an attribute table
- a query
- a FUSE daemon
- a capabilities table
- any caller outside `TestFileTree.ailang`

`FileTree_Resolve` pastes each path component into the SQL text. An attribute query cannot be built that way. A name that contains a quote changes the statement.

---

## Turning FileTree on does not give privacy or a second user

`Schema.ailang` seeds the default user with `crypt('password', gen_salt('bf', 12))`. `Login.ailang` checks `crypt()` against `users.password_hash`. pgcrypto, today, is bcrypt for that password. `phase1-rls-pgcrypto-login.md` says so, and it says the `ROW LEVEL SECURITY` policies in that file are the plan. `Schema.ailang` contains no `ROW LEVEL SECURITY` statement. `CODE_STATUS.md` says the same.

The unlock order in the phase 1 note is the security model. Stage 1 is the unit and the login handing a session to Postgres. Blob encryption, and the LUKS partition in `phase2-luks-secure-boot.md`, come after that handoff. The session that comes back is supposed to be the principal that can see rows. That handoff is not what the running schema does. Programs that reach Postgres still share a connection. A second user has no row policy to be isolated by.

Wiring `FileTree_*` into Tracker before the session is the principal publishes every document to every connection that can run the SQL.

---

## What finishing it has to deliver

Five deliveries. The boot-path xattrs stay in place until these exist. FS-002 and FS-007 do not substitute for them.

### 1. `file_attributes(file_id, name, type, value)`

One row per Kanso attribute. `name` is the Kanso name (`BEOS:TYPE`, `MAIL:status`, `META:email`), with no `user.kanso.` prefix and no 255-byte xattr cap. `type` is the same `uint32` type code the xattr header stores. `value` is the payload, at the size Mail and Tracker actually write.

Mail and Tracker queries become SQL against this table. `fs_create_index` on the projection records that an index exists; the index is a SQL index. A volume with the index does not walk the disk. Live queries are notifications from the commit that wrote the row, not a second scan.

The unused `files.metadata` text column is not this table. One text cell cannot be indexed per attribute name, and it cannot hold a typed value beside a string.

### 2. A package is a set of rows that become visible in one transaction

The downloaded file stays an hpkg. Kanso's solver stays libsolv (`src/kits/package/solver/libsolv` in the Kanso tree Kanso vendors). libsolv decides which packages. The VFS does not become a solver.

Activation is a commit. The names, the attributes, and the fact that the package is installed become visible together. A failed install leaves no half-published name. Removal is the reverse commit. `packages` today is one registry row with a `binary_path`. That row is the catalog entry. It is not the set of files.

### 3. The principal is the session

A capability is `(session, object, verb)`. The object is a `files` id, a package, or a prefix the session was given. The verbs stay the ones `SANDBOX_JAIL.md` names: read, write, exec, net. The columns do not go on `applets` or `packages`. The schema comment already forbids that.

A file the session was not given has no name. `readdir` does not return it. `open` of a guessed path is "not found". A permission error would admit the name. `files.owner` and `files.permissions` are not this check. They default to `root` and `420`, and no policy reads them.

Phase 1 row-level security, once it is in `Schema.ailang`, hides rows from a SQL role. The projection has to hide the name from `open` and `readdir` as well. One without the other leaves a side door.

### 4. A POSIX projection the kernel mounts

The apps being ported are static. They call `open`, `mmap`, and `readdir`. A static binary has no dynamic linker interposition, so `LD_PRELOAD` cannot redirect those calls. The projection is a filesystem the kernel mounts. The process's path walk enters it the way it enters ext4.

`SANDBOX_JAIL.md` v2 is that projection: FUSE in front of FileTree, with the capability check on open. The daemon is not written. display.x may prompt. The daemon enforces. display.x does not open blobs for the app.

### 5. Documents are rows and blobs. Payloads and private caches stay files

User documents are a `files` row plus `/data/blobs/{uuid}.blob`. That split is what `FileTree.ailang` already does for the bytes. Attributes of those documents are the `file_attributes` rows in delivery 1.

Package payloads stay real files the kernel can `mmap`. Program-private caches stay real files. Chrome's profile is the case `SANDBOX_JAIL.md` already quarantines at `/data/sandboxes/chrome/home`. Those bytes are not `files` rows and they are not `bytea`. Putting them in Postgres rows writes them through the WAL, and the WAL does not survive a browser cache or a package payload.

Their names exist only inside the projection. The process sees `$HOME` or `/usr/bin/<App>` because the mount put that name there. The directory under `/data/sandboxes` and the payload file are not a second path the process can open by walking the host tree.

---

## The jail and the three kernel options are costumes until the projection exists

The guest kernel that was built (`/home/bob/kanso-br/build/linux-6.6.18/.config`) and the AOS board config (`board/ailang_os/linux_alldrv.config`) both have:

- `# CONFIG_USER_NS is not set`
- `# CONFIG_FUSE_FS is not set`
- `# CONFIG_OVERLAY_FS is not set`

`CONFIG_NAMESPACES` is on, and so are the UTS, time, IPC, PID, and network namespaces. A root mount namespace is a kernel feature that exists. The jail that would use it is not built. `SANDBOX_JAIL.md` v0 is what runs: `Init.ailang` creates `/data/sandboxes/{chrome,grok}/{home,tmp}`, mounts tmpfs on the `tmp` directories, and chowns them. v1 (`unshare` plus an overlay) and v2 (the FUSE projection) are not wired. BusyBox on the image does not ship `unshare`.

Turning those three options on, and writing the mount-namespace jail, still leaves Mail scanning xattrs and still leaves a static app on the host tree. Both are costumes until `file_attributes`, the session principal, and the mounted projection exist.

xattrs remain the boot path for the apps being ported now. They stay broken for an attribute that does not fit in the 4 KiB block, for a name that does not fit in 255 bytes, for a query, for a copy, and for a symlink.

---

## Implementation plan

The implementation plan is in `docs/aos/vfs/`:

| Doc | Chunk | Summary |
|-----|-------|---------|
| `VFS-PLAN.md` | — | Master overview, phases, architecture (no FUSE), dispatch order |
| `VFS-A-PG-PARAMS.md` | A | PG parameterized queries — Extended Query protocol, BYTEA bind, fixes SQL injection |
| `VFS-B-FILE-ATTRIBUTES.md` | B | `file_attributes` table, attribute CRUD, FileTree conversion to parameterized queries |
| `VFS-C-FOLDER-LAYOUT.md` | C | Shared/user/sandbox folder structure, `Schema_CreateUser`, `Schema_CreateSandbox` |
| `VFS-D-INDEXES-QUERIES.md` | D | Attribute indexes, SQL query engine, LISTEN/NOTIFY live queries |
| `VFS-E-PACKAGE-ACTIVATION.md` | E | Atomic package install/remove as PG transactions |

FUSE was removed from the plan. libkanso is the projection for ported Kanso apps. See `VFS-PLAN.md` for the rationale.

---

## Left unchanged

`Kanso/docs/plan/lanes/G34-PORTS-kansoports-hpkg-vfs.md` is the ports plan. This document does not amend it. No recipe is rewritten here, no app is ported, and none of `FileTree.ailang`, `Schema.ailang`, or the Kanso filesystem sources are changed.
