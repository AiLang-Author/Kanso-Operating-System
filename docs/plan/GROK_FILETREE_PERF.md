# Brief: make FileTree fast

The leak is fixed (d50b01f). This brief is about time. Postgres does most
of the work: in the baseline it used 6.7 s of CPU against 1.6 s for the
file-tree server. The queries are small. There are too many of them, and
each one is planned from scratch.

Read first: `FILETREE_KERNEL_VIEW.md`, `src/kanso/init/FileTreeKernel.ailang`
(FUSE), `src/kanso/vfs/FileTree.ailang` (queries and gate),
`src/kanso/init/ailang-lib/Library.PostgreSQL_Complete.ailang` (protocol).

## Measure

`scripts/filetree-bench.sh`, inside a QEMU guest with an account signed in.
Baseline, 2026-12-17, d50b01f, QEMU/KVM, 2 GB, 4 CPUs:

| Step | Seconds |
|---|---|
| create 200 small files | 3.47 |
| `ls -l` of 200 files | 0.98 |
| read 200 small files | 1.67 |
| write 20 MB | 1.16 |
| read 20 MB | 0.40 |
| remove 200 files | 2.94 |

One stat: 7 queries, 372 system calls. One small create: 16 queries, 763
system calls. Bytes kept: 0.

Wall times move by about 25% between runs, so run it three times. The query
and system call counts are the steady numbers. Put before and after in each
commit message.

What one create sends, traced: the same ancestor-path query 8 times,
`SELECT current_user` 8 times, the node row 3 times. 1262 system calls were
495 `read`, 696 `clock_gettime` and 36 `write`.

Add two columns to `FtProbe` first, so every op shows its cost: `us=`
(CLOCK_MONOTONIC microseconds) and `q=` (queries sent; count in `PG_Query`,
`PG_QueryParams` and the prepared path). It must stay free when
`/etc/kanso/ftprobe` is absent.

## Fix, in this order, one commit each

1. **Ask for the role once.** `FT_CurrentRole` runs a query for every gate.
   Keep the role in the connection block itself (`PG_Connect` and
   `PG_ConnectUnix` allocate 40 bytes; grow it, zero it, free it in
   `PG_Disconnect`). Do not key a cache by connection address: PID 1 frees
   and reuses them, and one account would get another's role. `SET ROLE` on
   a connection clears the kept value.
2. **Build the path only for sandboxes.** `FT_Gate` builds the full path and
   then allows every role that is not a sandbox; row security does the work
   for those. Ask `FT_IsSandbox` first and return 1 when it is not one. A
   sandbox takes the whole path as today, and a hidden or missing node is
   refused. 818148e on the PC had this right.
   While there: when the role cannot be read, `FT_Gate` and
   `FT_CheckAccess` allow. Make them refuse.
3. **Prepare the hot queries.** Planning takes 0.65 ms and running 0.08 ms.
   Use named prepared statements per connection for lookup, node row, list,
   blob uuid, size update and the ancestor path. `PG_Prepare` and
   `PG_Execute` exist but nothing uses them, so test them for leaks and for
   NULL columns first. An error on a statement must leave the connection
   usable.
4. **Read the socket in blocks.** `PG_ReadQueryResponse` does one `read` for
   the type byte, one for the length and one for the body, with a clock call
   around each. Give the connection a receive buffer (16 KB), read what is
   there and parse from it. Check the clock only when a read has to wait.
   Keep the 30 s timeout. Bytes left after ReadyForQuery stay for the next
   reply.
5. **One query per lookup.** `FtK_DoLookup` finds the id, gates it, gates it
   again in `FileTree_StatNode`, then reads the row. One query can return
   the row for (parent, name); gate once. `FtK_DoOpen` and `FtK_DoGetattr`
   also gate once.
6. **Index (parent_id, name).** There is only `idx_files_parent`, so a
   lookup in a folder of 5,000 files reads 5,000 rows. Add a plain index in
   `VFS_Schema.ailang` next to it. Not UNIQUE: that needs a check of the
   existing rows first. Bench with a 5,000-file folder.
7. **List a folder once.** `FtK_DoReaddir` runs the whole listing again for
   every chunk, so a big folder costs the square of its size. Keep the
   result in a handle made at OPENDIR and freed at RELEASEDIR. Then offer
   READDIRPLUS (op 44, INIT flags bits 13 and 14), so `ls -l`, `find` and
   `git status` do not ask for each file.
8. **Stop asking for nothing.** Answer FLUSH (op 25) with ENOSYS; the kernel
   then stops sending it. GETXATTR (op 22) arrives once per write and is
   always refused for `security.capability`; see whether the kernel can be
   told not to ask.

Steps 1 to 5 should bring a stat to 1 query and a create to 5 or fewer, with
a few dozen system calls. If a step does not move the numbers, say so and
leave it out.

## Ask before doing

- `synchronous_commit` or `fsync` changes. That is a data-loss decision.
- Entry or attribute timeouts above 1 s. The socket side changes files too.
- Blob file descriptors held across requests, or FUSE passthrough.
- Anything that answers a request without row security or the gate.

## Rules

- Who is let in does not change, except the refusal in step 2. Two accounts,
  a guest and a sandbox must see exactly what they see today: the boot line
  `[INIT] access OK`, and `TestRLS`, `TestVisibility` and `TestCapabilities`.
- Bytes kept stays 0. Free what you allocate on every return.
- Build with `src/kanso/init/ailangc.sh` and AILang cf417014 or later.
  `NumberToString` leaked before that; an older compiler builds a broken init.
- Test in QEMU, signed in, and reboot the guest once with the new init
  before it goes near the PC. Keep the old `/sbin/init` beside it. Do not
  install an init built from uncommitted edits.
- Do not build or run the GPU programs in AILang `dev/compiler-regression`.
- No new daemon, no second protocol, no bypass of FileTree.
