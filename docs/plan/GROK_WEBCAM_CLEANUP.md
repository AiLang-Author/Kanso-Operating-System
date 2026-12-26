# Brief: webcam cleanup, and large files out of the VFS data path

Written 2026-12-22, after a design review of the uncommitted webcam work
in this tree against `docs/plan/MEDIA_DESIGN.md`, `docs/plan/SANDBOX.md`
("Audio"), `docs/plan/GROK_WEBCAM.md`, and `CLAUDE.md`. The facts on the
Phenom are in `docs/plan/GROK_WEBCAM_FINDINGS.md`. Read it first.

The webcam's base layer is right: kanso-camera is the only process that
opens `/dev/video*`, frames go through a memfd ring with an eventfd and
release stores, peers are named by pidfd and a root-owned exe, and there
is no udev, D-Bus, portal, or PipeWire camera node. Keep all of that.
This brief fixes the parts that drift from the Kanso API or from the
sandbox design, and one part that is wrong about what the VFS is.

## The rule this brief adds: the VFS is a gatekeeper, not a file system

FileTree does not store files. It manages them. A document's bytes are
`/data/blobs/<uuid>.blob` on ext4 (`src/kanso/vfs/UUIDStore.ailang`).
Postgres holds the `files` row: name, parent, owner, size, blob uuid,
attributes. File bytes never go into Postgres, at any size.

FileTree's job is to answer one question, "may this peer do this to this
document?" (`FT_Gate`), and then hand the peer the blob. File bytes do
not flow through FileTree. Copying them through a socket or a FUSE
daemon makes FileTree a bottleneck for every read, and a media player or
recorder reading through it is a buffer underrun waiting to happen.
`mmap` of a document must map the blob itself, not a buffer FileTree
fills.

What is wrong today:

- The FileTree socket moves at most 1 MiB per request
  (`kVfsIoCap`, `src/kanso/libs/libkanso/fs/vfs_session.h`), and `WRITE`
  replaces the whole blob. Every byte crosses the socket.
- The uncommitted `vfs_session.cpp` change sends anything larger to the
  `/users` FUSE mount. That keeps the gate, but FileTreeKernel copies
  every byte through the AILang daemon in 128 KiB chunks
  (`MAX_WRITE`, `src/kanso/init/FileTreeKernel.ailang`). It also retries
  `ENOENT` 8 times with `usleep(20000)` to hide a FUSE entry-cache
  window. It is a second data path, not a fix.

## Work

Order is dependency. Items marked **build** are decided. Items marked
**write up** are design questions: put the options in the named doc and
stop. Claude reviews before any of them are built.

### 1. Large files: gate, then hand out the blob fd (build)

- New FileTree socket verb, `OPENFD <id> <mode>`, with mode `r` or `rw`.
  FileTree runs `FT_Gate` for that peer and mode exactly as `READ` and
  `WRITE` do today. On yes it opens `/data/blobs/<uuid>.blob` with
  `O_RDONLY` or `O_RDWR` and sends the fd with `SCM_RIGHTS`. On no it
  sends the same refusal `READ` sends. The fd is the permission. FileTree
  never sees the bytes after that.
- Revoking a grant stops the next `OPENFD`. It does not take back an fd
  the app already holds: that fd keeps working until the app closes it.
  Unix open files work the same way, and so does an open on the FUSE
  view unless FileTree re-checks every read. This is a known limit, not
  a way around `FT_Gate`. Write it next to the verb in the design doc.
- libkanso (`vfs_session.cpp`): a document descriptor whose size, or
  whose requested range, passes `kVfsIoCap` uses `OPENFD` once and does
  `pread`/`pwrite`/`mmap` on that fd. Delete `kernel_document()`,
  `kernel_range_io()`, and the `ENOENT` retry loop. Do not route through
  the `/users` mount.
- On close of a written fd, libkanso tells FileTree (`CLOSED <id>`), and
  FileTree `fstat`s the blob, updates `blob_size` and `modified_at`, and
  bumps the change counter so watchers see the save. FileTree never
  trusts a size the client sends.
- `/sandboxes` stays socket-only for now, as it is today.
- Whether small documents should also use `OPENFD`, so there is one
  data path at every size, is the user's call. Leave the socket path for
  files under 1 MiB unchanged and say so in the doc.
- Write the verb into `docs/plan/IPC_TRANSPORT.md` or the FileTree doc
  it belongs in, with the rule above in plain words.
- Test: the 2.8 MB `camera.mov` save from CodyCam, a 200 MB file
  `pread` at a few offsets, and an `mmap` of a 50 MB document, under a
  peer the gate allows and one it refuses. The refused peer gets no fd.

### 2. The FUSE view for Linux programs (write up)

Linux programs (bash, git, editors) reach `/users` through the FUSE
mount, and that still copies every byte. FUSE passthrough
(`FOPEN_PASSTHROUGH` with a backing fd: FileTree registers the blob fd
and the kernel does the I/O on it) is in Linux 6.9 and later. The image
kernel is 6.6.18 (`kanso_qemu_x86_64_defconfig`). Write the option and
the kernel bump it needs into `docs/plan/FILETREE_KERNEL_VIEW.md`. Do not
change the kernel version. That is the user's decision. While you are in
that doc, its header still says "Nothing here is built yet". K1 to K3
are built. Correct it.

### 3. The camera grant (build the first part, write up the second)

`set_principal` in `src/kanso/servers/media/camera/Identity.cpp` allows
by basename (`iceweasel`, `Iceweasel`, `CodyCam`, `kanso-camera-test`).
`Cap_Check` is never called. The seeded `iceweasel/device/camera` row is
not read. CodyCam has no row and is allowed.

- Build: match the full exe path from the pidfd against the catalog
  program path, as SANDBOX.md says, not the basename. Keep the list in
  one table at the top of the file with a comment that it stands in for
  the grant until the next part exists. Add the CodyCam row to
  `VFS_Schema_SeedCapabilities` so the table and the database say the
  same thing.
- Write up, in SANDBOX.md "Audio": how a root C++ service asks for a
  grant. `Cap_Check` exists only in the VFS process, and the microphone
  design has the mixer calling it too, so this blocks the mic as well.
  The proposal to write down: a `CAPCHECK <principal> <kind> <object>
  <verb>` verb on the FileTree socket, accepted only from a root peer,
  answered by the VFS with `Cap_Check`. Say what happens to an open
  stream when the VFS is down (the stream stays open; new opens are
  refused).
- The uid 0 shortcut in `Identity.cpp` (root skips the cgroup check)
  stays for the service and the test tool. Say in the comment that it
  must not become how a Media Kit node gets the camera. See item 5.

### 4. media_server finds the video input by kind and format (build)

The `MediaServerApp.cpp` diff picks the video input with
`strcmp(slot->name, "Camera")`. Upstream's media server picks the
default video input by `B_PHYSICAL_INPUT` plus an output of
`B_MEDIA_RAW_VIDEO`, and stores the choice in the media settings. Do the
same: a physical input whose output format is raw video is a video
input, and every other physical input stays an audio input. If the
register request does not carry the output format, add it to the
request. Source only. Do not restart `media_server` (pid 890) on the
Phenom. The Media preferences "Video input" menu (findings item 6) will
store its choice where this reads it.

### 5. Who hosts the Camera BMediaNode (write up)

`GROK_WEBCAM.md` step 5 says kanso-camera registers the node. kanso-camera
is not a BApplication and links only libjpeg and threads. Write the two
options into step 5 and stop:

- A node in a media add-on inside `media_server` (decision 7 merged the
  add-on server into it), reading the camera socket. This is the
  upstream shape. It runs as root, so every BMediaRoster app reaches the
  camera with no per-app grant, unless the node carries the consumer's
  identity through.
- A producer node created in the app's own team, which opens the camera
  socket itself, so the app's own pidfd is what kanso-camera checks.
  `GetVideoInput` would return a node the kit makes in the caller.

State which one keeps "native apps go through the same grant check" true.

### 6. Capture device ids come from one place (write up)

`CaptureList.cpp` reads `/proc/asound` and names inputs `alsa-SB-0` or
by USB bus path. `kanso-audio-policy` names the same inputs in PipeWire
as `kanso-cap-<card>-<device>`. When microphone `OPEN` lands, the
presenter would have to map one onto the other. In MEDIA_DESIGN.md,
under "Policy choice", write that both names come from one function and
how the mic `OPEN` finds the PipeWire node from a `DEV` id. Choosing a mic
per call also changes "Decisions taken" item 1 (the presenter is one
capture stream). Write that change there.

### 7. One sentence on clocks (doc fix)

The findings say the camera and mic "share `CLOCK_MONOTONIC`" and also
that mic samples are "stamped on the playback clock". Those differ.
State it once, in GROK_WEBCAM.md and the findings note: camera frames
carry `CLOCK_MONOTONIC`; mic samples carry the device position; a
recorder or a call converts with the presenter's TimeSource (real time
is monotonic). The Camera node stamps buffers in performance time.

### 8. Small fixes (build)

- `Identity.cpp`, `ServiceFd.cpp`, `ConnectionRing.cpp`: drop the
  `#define SYS_pidfd_send_signal`, `SYS_pidfd_open`, and `SO_PEERPIDFD`
  fallbacks. CLAUDE.md forbids defining names the kernel owns. Buildroot
  glibc is 2.38 with 6.6 headers: use `pidfd_send_signal()` and
  `pidfd_open()` from `<sys/pidfd.h>`, and `SO_PEERPIDFD` from
  `<sys/socket.h>`. If a header lacks one, stop and say which.
- `src/kanso/apps/codycam/RecordClip.cpp`: the variable `avi` holds the
  QuickTime format. Rename it.
- `GROK_WEBCAM.md`: replace "What is missing today (checked on the PC,
  2026-12-16)" with three lines on what is live, pointing at the
  findings note.
- `App-Store-Scripts-Tools-Packager/kpac-publish.sh` (skip an already-signed archive) is not
  webcam work. Leave it alone in this brief. When commits are asked for,
  it is its own commit.

## Rules

- Do not commit, do not push. Leave the tree for Claude to review. When
  the user asks for commits: Ailang-author (bob@pop-os.lan), no
  co-author trailer, named files only.
- Do not touch the Phenom (root@10.42.0.240). No deploys, no restarts,
  no reboot. This brief is source and docs. All the constraints in the
  findings note still hold.
- Compile-check guest code from `build-guest` with the Buildroot
  toolchain and the guest flags in the findings note. `scripts/shim_audit.sh`
  must stay at 0 unregistered.
- Do not edit `src/haiku-upstream/`, `src/linux-upstream/`,
  `src/kanso/libs/libkanso/port/Port.h`, or `docs/plan/lanes/vfs/*`.
- Do not revert or rewrite other uncommitted changes in this tree. Only
  the files this brief names.
- One function per operation, comments that state what is true.

## Done means

Items 1, 3 (first part), 4, and 8 are built and compile for the guest.
Item 1's test passes in the QEMU guest, not the Phenom. Items 2, 3
(second part), 5, 6, and 7 are written in the named docs as options or
statements, with nothing built for them. A short list at the bottom of
this file says what was done and what was not.

## What was done (2026-12-22)

Built, and compiled with the Buildroot toolchain in `build-guest`:

- Item 1. `OPENFD` and `CLOSED`. Past 1 MiB, libkanso reads and writes the blob fd. The `/users` FUSE fallback and its ENOENT retry are gone. Files under 1 MiB stay on the socket. `/sandboxes` still returns EFBIG past the cap.
- Item 3, first part. The camera allow list matches the full exe path. CodyCam is in the schema seed, for a new database.
- Item 4. A physical input whose output format is `B_MEDIA_RAW_VIDEO` is the video input. Source only. The Phenom `media_server` was not rebuilt and was not restarted.
- Item 8. `pidfd_send_signal` and `pidfd_open` come from `<sys/pidfd.h>`. That header declares them without `extern "C"`, so the three includes are wrapped and the calls link to glibc. `RecordClip`'s format variable is `mov`. `GROK_WEBCAM.md` points at the findings note for what is live.

Item 1's test passed in the QEMU guest, against the new `kanso-ftsrv-serve` and the new `libkanso.so`, on the guest's postgres and `/data/blobs`. A 2.8 MB write, `pread` at offset 0 and 209715196 of a sparse 200 MB file, an `mmap` of 50 MB, an allowed peer got the blob fd, and a missing id and uid 65534 got no fd. `/sbin/init` was not replaced. The EFI loader has no menu, so a bad init cannot be rolled back without stopping QEMU. The running init does not serve `OPENFD` yet.

`scripts/check_init_syscalls.sh` reported 51 syscalls. `scripts/shim_audit.sh` reported 0 unregistered.

Written, and not built: item 2 (FUSE passthrough needs Linux 6.9; the image stays 6.6.18), item 3's `CAPCHECK` verb, item 5 (who hosts the Camera node), item 6 (one function for the capture id and the PipeWire name), item 7 (the clock sentence).

Not started: Iceweasel, the Camera node, microphone OPEN, the CodyCam window, the Media preferences menus, Telegram.

The Phenom was not touched. Nothing was committed.

Extra files this brief did not name: `src/kanso/init/Syscalls.ailang` (`fstat`, `sendmsg`), `src/kanso/vfs/FileTree.ailang` (blob path and measured size), `src/kanso/init/FileTreeServe.ailang` (the two verbs), `src/kanso/libs/libkanso/fs/descriptors.h`, `src/kanso/libs/libkanso/fs/descriptors.cpp`, `src/kanso/init/tests/ftsrv_serve.ailang` (a host path uses the unix socket, so the guest test can reach postgres), `src/kanso/init/tests/openfd_check.cpp`, `src/kanso/init/tests/openfd_preload.c`.

## Follow-up (2026-12-22)

Done:

- One pidfd wrap, `src/kanso/kits/media/pidfd_compat.h`. `ServiceFd.cpp`, `ConnectionRing.cpp`, and `Identity.cpp` include it. `SHIM_REGISTER.md` row S-17. Delete that header when Buildroot's glibc guards `<sys/pidfd.h>`. `scripts/shim_audit.sh` reported 0 unregistered.
- A bare `ERR` on `OPENFD` means the init does not know the verb. libkanso returns EFBIG and logs `kanso filetree: OPENFD: init is too old`. It does not fall back to the `/users` mount. The new init's own `OPENFD` failures say `ERR openfd`.
- Second guest, port 2225. Image `/home/bob/kanso-vm/openfd-images/kanso-usb.img`, a copy of the dev disk. The new `/sbin/init` (760062 bytes) and the new `/usr/lib/libkanso.so` were written into that copy together, before it booted. `/usr/lib64` is a symlink to `lib`.
- On that guest, `openfd_check kanso/filetree` used `\0kanso/filetree` served by PID 1. Save of 2800000 bytes, `pread` at 0 and 209715196, `mmap` of 52428800 bytes, an allowed peer got the blob fd, a missing id and uid 65534 got no fd. `openfd check passed`.
- A Kanso app, through `BFile`, saved 3000000 bytes under `/users/admin/Desktop` and removed the file. `kanso app saved 3000000 bytes`.

Not done: Iceweasel, the Camera node, microphone OPEN, the CodyCam window, the Media preferences menus, Telegram. Nothing committed. `/home/bob/kanso-vm/kanso-dev.img` still has the old init and the old libkanso. That guest was shut down and was not booted again.

The copy's boot script keeps the QEMU address 10.0.2.15. That edit is only in the copy. The login picture on that guest was stopped so PID 1 would open the filetree socket. Root's password on the copy is empty. SSH stays key-only.

## Follow-up 2: OPENFD refusals carry their errno (build)

Added after Claude's review, 2026-12-22.

`FtSrv_DoOpenFd` in `src/kanso/init/FileTreeServe.ailang` answers every
failure with `ERR openfd`: a gate refusal, a missing id, a bad mode, a
failed send. `errno_of_err_line` in
`src/kanso/libs/libkanso/fs/vfs_session.cpp` maps that to `EIO`, so an
app the gate refuses sees an I/O error.

- Use the reply words the other verbs use. A gate refusal is
  `ERR permission`, which `errno_of_err_line` already maps to `EPERM`.
- A missing id, or a row with no blob, is `ERR missing`. Add `missing`
  to `ENOENT` in `errno_of_err_line`.
- A bad request line stays `ERR openfd` (`EIO`). So does a failed open
  of the blob or a failed send.
- A bare `ERR` stays "init is too old". Do not change that check.
- Test on the port 2225 guest: uid 65534 gets `EPERM`, a missing id gets
  `ENOENT`, an allowed peer still gets the fd. Install the rebuilt init
  and libkanso into that copy together, as before.
- Same rules: no commits, no push, do not touch the Phenom.

Done (2026-12-22), port 2225:

- `FtSrv_DoOpenFd` now says `ERR permission` when the gate refuses a row that has a blob, `ERR missing` when the id is absent or the row has no blob, and `ERR openfd` for a bad line, a failed open, or a failed send. `errno_of_err_line` maps `missing` to `ENOENT`. `permission` stays `EPERM`. A bare `ERR` is still "init is too old".
- The rebuilt `/sbin/init` (760157 bytes) and `/usr/lib/libkanso.so` were written into `/home/bob/kanso-vm/openfd-images/kanso-usb.img` together, while that guest was stopped, then it was booted headless on port 2225 again.
- `openfd_check kanso/filetree` against PID 1: an allowed peer got the blob fd. Id 999999999 replied `ERR missing`. A directory row (no blob) came back errno 2 (`ENOENT`) through libkanso. A bad mode stayed `ERR openfd`. Uid 65534 replied `ERR permission` and libkanso returned errno 1 (`EPERM`). `openfd check passed`.

Not done: CAPCHECK, the Camera node, Iceweasel, microphone OPEN, the CodyCam window, the Media preferences menus, Telegram. Nothing committed. The dev image and the 2.1 guest were not touched. The Phenom was not touched.

## CAPCHECK (2026-12-24)

Guest: QEMU, SSH `127.0.0.1:2227`. Image `/home/bob/kanso-vm/capcheck-main/rootfs.ext2`, a copy of `/home/bob/kanso-br/images/rootfs.ext2`. The new `/sbin/init` and `/usr/bin/kanso-camera` were written into that copy before its first boot. `/usr/lib/kanso/kanso-login` was removed only in the copy, so the factory admin session starts and the filetree socket opens. Port 2224 was not used. Port 2226 was already another guest. The Phenom was not touched. The guest was stopped after the checks. Nothing was committed.

Done:

- `CAPCHECK <kind> <object> <verb>` on `\0kanso/filetree`, with one or two pidfds. The asker is the socket peer (`SO_PEERPIDFD`). It must be a root-owned executable matching `kanso-camera`, `media_presenter`, or `media_server`, running as root or in the cgroup of the session named by `/run/kanso/active-uid`. Its uid is not the proof. One pidfd is the subject. Two pidfds: the direct peer must pass that same service test, and the second handle is the subject. The subject must be the session uid, in that session's cgroup, from a root-owned executable. The reads are kept only if the handle is still alive, then the catalog row (`COALESCE(sandbox id, package name)`) and `Cap_Check`. The answer is `OK` or `ERR permission`. Nothing is cached. `recvmsg` was already registered; `scripts/check_init_syscalls.sh` reported 54 syscalls.
- kanso-camera. `LIST` is any session peer, and root may connect so the test tool can list. `OPEN` asks `CAPCHECK`. A peer that sends one consumer pidfd is checked as a forwarder. Otherwise the peer is the subject. `REVOKE` runs the same check again and closes a stream that fails. The uid 0 shortcut does not cover `OPEN`. The mixer and `media_server` were not changed.
- The `iceweasel` and `CodyCam` rows `("device", "camera", "capture")` are still in `VFS_Schema_SeedCapabilities`. A `packages` row names `/usr/bin/CodyCam` as `CodyCam`, which is that grant's principal. CodyCam stays unjailed.
- On the guest, with `KANSO_CAMERA_FIXTURE=1` set only in that guest's service row (the image has no webcam; the env is not in the schema seed):
  - `/usr/lib/iceweasel/iceweasel` opened `fixture` and got `OK 320 240 30 3` plus the memfd and the eventfd.
  - `/usr/lib/mailhound/mailhound`, which has no camera row, was refused. One log line: `kanso-camera: refused OPEN for /usr/lib/mailhound/mailhound: not granted`.
  - `media_presenter` forwarding the granted app's pidfd was allowed. Forwarding the ungranted app's pidfd was refused, with one log line naming mailhound.
  - `iceweasel` forwarding the granted app's pidfd was refused.
  - A pidfd of a killed process was refused.
  - `DELETE` of iceweasel's camera grant, then `REVOKE`, closed the open stream (`closed` on the holding connection).
- `scripts/shim_audit.sh` reported 0 unregistered.

Not done: the Camera node, Iceweasel, microphone OPEN, the CodyCam window, the Media preferences menus, Telegram. Nothing committed. The Phenom was not touched.
