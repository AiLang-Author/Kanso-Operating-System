# Brief: make FileTree fast

Steps 1 to 8 are done (62a9b70 to e6259ef). This revision adds steps 9 to
13. Same rules as before; they are at the end.

Read first: `FILETREE_KERNEL_VIEW.md`, `src/kanso/init/FileTreeKernel.ailang`
(FUSE), `src/kanso/vfs/FileTree.ailang` and `FileTreeEdit.ailang` (queries
and gate), `src/kanso/init/ailang-lib/Library.PostgreSQL_Complete.ailang`
(protocol).

## Where it stands

`scripts/filetree-bench.sh` in QEMU, 200 files unless noted:

| | Start (d50b01f) | Now (e6259ef) |
|---|---|---|
| One stat | 7 queries, 372 system calls | 0 to 1 query, 6 to 19 system calls |
| One small create | 16 queries, 763 system calls | 8 queries, 91 system calls |
| `ls -l` of 200 files | 0.98 s | 0.09 s |
| Read 200 small files | 1.67 s | 0.10 s |
| List 5000 files | 11 s | 0.1 s |
| Read 5000 files | 12 s | 1.9 s |

What is left is the create and write path. Where the 8 queries of one small
create (`echo hi > f`) go now:

| # | Request | Query | Needed |
|---|---|---|---|
| 1 | LOOKUP | name in parent: none | yes, the kernel asks |
| 2 | CREATE, `FtK_NameFree` | name in parent again | no, see step 12 |
| 3 | CREATE, `FileTree_CreateFile` | ancestor path | sandbox only, see step 11 |
| 4 | CREATE | INSERT ... RETURNING id | yes |
| 5 | CREATE, `FileTree_SetMode` | UPDATE permissions | no, see step 12 |
| 6 | CREATE, `FtK_EntryReply` | the new row again | no, see step 12 |
| 7 | WRITE, `FTE_BlobOf` | blob uuid | once per open, see step 13 |
| 8 | WRITE, `FTE_SetSize` | UPDATE blob_size | yes, while the file grows |

Steps 11 to 13 should bring a small create to 3 queries and a write into an
open file to 1. If a step does not move the numbers, say so and leave it
out.

## Fix, in this order, one commit each

9. **Make "bytes kept" exact.** The script adds up the `b=` columns of the
   last 20 probe lines, so a listing that is freed in the next 5 s line
   shows as kept (the 49920 in 44ceff5 and e6259ef). Read the probe's
   `live=` before the first step and again after the last, once the server
   is idle and a new line has been written, and print the difference. Kept
   must be 0 with a 5000-file folder.
10. **No dot attributes in READDIRPLUS.** For `.` and `..` the kernel throws
    away the attributes (`fuse_direntplus_link` returns early for them).
    `FtK_ListChunk` still runs `FileTree_NodeRow` for the folder,
    `FileTree_GetInfo` and `FileTree_NodeRow` for its parent: three queries
    per listing, and the parent's row is read without the gate. Send the
    two dot entries with a zero attribute block and no query. Keep the
    `..` inode number from `FtK_DotDot` only where plain READDIR needs it.
11. **The path only for a sandbox on create.** `FileTree_CreateFile`,
    `FileTree_CreateDir` and `FileTree_CreateLink` build the parent's full
    path and then `FT_CheckAccess` allows every role that is not a sandbox.
    Do what step 2 did for `FT_Gate`: read the role first (it is cached),
    build the path only for a sandbox, and refuse when the role cannot be
    read.
12. **One query for the new row.** Make the create a single statement:
    - put `permissions` in the INSERT, so `FileTree_SetMode` is not needed
      after it;
    - `RETURNING id, type, blob_uuid, blob_size, owner, permissions,
      link_target`, and build the entry reply from that row with
      `FtK_EntryFromRow`, as LOOKUP does;
    - insert only when the name is free:
      `INSERT ... SELECT ... WHERE NOT EXISTS (SELECT 1 FROM files WHERE
      parent_id = $1 AND name = $2)`. No row back means the name is taken:
      answer EEXIST and delete the blob that was just made. That replaces
      `FtK_NameFree` for CREATE and closes the gap between its check and
      the insert. Row security still applies to the insert and its
      `WITH CHECK`.

    Do the same for MKDIR and SYMLINK if they share the pattern. A sandbox
    still gets the path check from step 11 first.
13. **The blob uuid once per open.** WRITE looks the uuid up every time.
    Give OPEN and CREATE a file handle as OPENDIR has (`FtK_DirHold`): a
    slot with the file id, the uuid text and the size known at open, freed
    at RELEASE. WRITE and READ take the uuid from the slot when the handle
    and node match, and fall back to the query when there is no slot.
    - Keep only the uuid text, not an open descriptor. Held descriptors
      need a yes first (below).
    - The gate and `FtK_InScope` still run on every request, as now.
    - When the write does not move the end of the file past the size in
      the slot, skip `FTE_SetSize`. When it does, update the row and the
      slot.
    - A file deleted while open: `UUID_WriteAt` opens with `O_CREAT`, so a
      write through a kept uuid would make a blob that no row points to.
      Open without `O_CREAT` on this path and answer ENOENT.
    - RELEASE arrives with pid 0 like RELEASEDIR: free the slot before the
      gate, as 44ceff5 does.

## Ask before doing

- `synchronous_commit` or `fsync` changes. That is a data-loss decision.
- Entry or attribute timeouts above 1 s. The socket side changes files
  too.
- Blob file descriptors held across requests, or FUSE passthrough.
- Anything that answers a request without row security or the gate.

## Rules

- Who is let in does not change. Two accounts, a guest and a sandbox see
  exactly what they see today: the boot line `[INIT] access OK` with the
  same counts, and `TestRLS`, `TestVisibility` and `TestCapabilities`.
- Bytes kept stays 0. Free what you allocate on every return.
- Run `scripts/filetree-bench.sh` three times before and after each step,
  and once with a 5000-file folder, and put the numbers in the commit
  message. Query and system call counts are the steady numbers; wall time
  moves by about 25%.
- Build with `src/kanso/init/ailangc.sh` and AILang cf417014 or later.
  `NumberToString` leaked before that; an older compiler builds a broken
  init.
- Test in QEMU, signed in, and reboot the guest once with the new init
  before it goes near the PC. Keep the old `/sbin/init` beside it. Do not
  install an init built from uncommitted edits.
- Commit and push each step to main when it passes.
- Do not build or run the GPU programs in AILang `dev/compiler-regression`.
- No new daemon, no second protocol, no bypass of FileTree.
