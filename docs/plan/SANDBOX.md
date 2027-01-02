# JAIL-001: Jailed applications

A browser, a chat client, any program that reads the internet: Kanso
treats each one as a malware vector. It runs in a jail that assumes the
whole process is compromised, not only a script inside it. The jail
does not tell the program what it may not touch. The program lacks the
means to touch it.

Three rules decide what a jailed program can reach:

- **Opening a file is permission to access that file.** Nothing else
  in the home folder is visible.
- **Installing an application is not permission to access everything.**
- **Connecting to the internet is not permission to export
  everything.**

The user does not manage a policy. The catalog decides, and the rules
above do the rest. This design reuses Init, the session cgroups, the
VFS capability tables and the package database. It adds no container
manager and no policy framework.

## Binding rules

1. **Trust is affirmative.** A program runs on the host only when it is
   part of the base image or a system package. Every other program runs
   jailed, under its catalog row or under the default row, or does not
   run. A missing row never means unrestricted.
2. **Fail closed.** If any step of building a jail fails (a namespace,
   a mount, a capability drop, seccomp, the cgroup, the firewall, the
   gate), the program does not run. There is no fallback.
3. **Allowlist, not concealment.** The jail's filesystem is built from
   named pieces. Read-only is not private: nothing of the host is
   visible unless a row names it.
4. **The host enforces.** Network, IPC and server rules are enforced
   outside the jail, whatever the program does inside it.
5. **Identity comes from the system.** Every identity the launcher,
   the gate and the servers act on comes from Init's state, never from
   the requesting process.
6. **Development exceptions are named.** A phase that has not landed
   yet is listed under "Gaps" with the probe items it leaves open. No
   exception is silent, and none is made to get an app to launch.

## Who may execute what

- Base image binaries (`/usr`, `/bin`, `/sbin`, `/lib`) run on the host.
- Every writable filesystem is mounted `noexec`: `/data`, `/tmp`,
  `/run`, `/dev/shm`, the account trees. A file a program writes can
  never be executed on the host.
- A third-party package's directory is mounted `noexec` on the host.
  Its programs execute only inside a jail, where the launcher binds
  that directory executable. Installing a package writes its catalog
  row (the default row unless the package names a stricter one).
- `noexec` stops `execve` from a mount. It does not stop an
  interpreter reading a script or a JIT making code in memory. The
  jail's seccomp, namespaces and gate are what contain such code.

## The launcher

Init builds jails in **`kanso-jaild`**, a small C++ program that Init
starts at boot through the machine service table, running as root.
PID 1 never mounts, unshares or execs for an app. The launcher builds
the jail itself. libkanso has no in-process jail.

- It listens on one abstract socket, `@kanso/init/jail`.
- It does no parsing or filesystem work in the listening process. Each
  accepted request forks a **construction worker**; the worker reads
  the request, builds the jail, and exits when the jail does.
- The request is a few text lines:
  `LAUNCH <catalog-id>`, then `ARG <text>` lines, then `END`. File
  descriptors for documents arrive with `SCM_RIGHTS` (J3). The caller
  sends nothing else: no paths, no flags, no environment.
- The worker checks, and refuses on any failure:
  - the peer's uid (`SO_PEERCRED`) is the active session's uid;
  - the peer is in that session's cgroup (`/proc/<pid>/cgroup` names
    `/kanso/session-<uid>`), so it was started by Init for that
    session, not by a jail or another account;
  - the peer is in the host mount namespace (a jailed process cannot
    ask for a jail);
  - the catalog id names a row with a binary, and that binary is
    root-owned and not writable by anyone else (J3: and its hash
    matches the installed package version).
- **Arguments are data.** An argument that begins with `-` is refused.
  Each is passed to the program as one positional argument. A row may
  name the only URL schemes it accepts.
- The environment is built by the worker from Init's state: `HOME`,
  `LANG`, `TZ`, `PATH`, the session user name. Nothing is inherited
  from the caller.
- The worker returns the jail's host PID and a pidfd. The caller is the
  app's launch stub (`Iceweasel`), which does not run inside the jail.

`load_image` in libkanso sends the request when the binary has a
catalog row.

## Building a jail

In the worker, in this order; any failure ends the worker and the
program never starts:

1. A cgroup `/sys/fs/cgroup/kanso/session-<uid>/jail-<id>-<n>` under the
   session's cgroup, so switching user freezes the jail with its
   session. `pids.max` (J1); `memory.max`, `memory.high`, `cpu.weight`
   once the kernel has the memory controller (J2).
2. `unshare` mount, PID, IPC and UTS namespaces (J2 adds network).
   Mount propagation is made private (`MS_REC | MS_PRIVATE`) before
   anything is mounted.
3. Fork. The child is PID 1 of the new namespace: the **jail
   reaper**. When it exits the kernel kills everything in the jail,
   so nothing outlives the app.
4. The reaper builds the root on a fresh tmpfs: the binds the row
   names, a fresh `/proc`, a `/dev` holding only the allowed device
   nodes, the per-account home and tmp. Then `pivot_root`, and the old
   root is detached (`MNT_DETACH`) and its directory removed.
5. The reaper forks the program. Before `exec` the program: joins
   nothing else, closes every descriptor above 2 (`close_range`),
   points 0-2 at `/dev/null`, sets `RLIMIT_NOFILE`, clears the
   inheritable and ambient capability sets and the bounding set, takes
   the account's gid and uid (which clears permitted and effective),
   sets `no_new_privs`, and installs the seccomp filter.
6. The reaper drops to the account's uid with no capabilities and
   waits for the program. Its exit status is the jail's.

## What the jailed program has

| Resource | Inside the jail |
|----------|-----------------|
| Libraries | `/lib`, `/lib64`, `/usr/lib` read-only. (A per-app library list replaces this when packages record their needs.) |
| System version | The App Store only: a copy of `/usr/share/kanso/base-provides`, to plan installs. |
| Programs | The app's own directory, read-only and executable. Not `/bin`, `/sbin` or `/usr/bin`. |
| `/etc` | Generated: `passwd` and `group` with one line each, `hosts`, `resolv.conf` pointing at the gate's resolver (J2), `fonts/`, `ssl/`. Nothing else of the host's `/etc`. |
| Home | `/data/sandboxes/<id>/users/<uid>/home` as `/root`, `tmp` as `/tmp`: private per account, `noexec`. |
| Shares | Downloads, `noexec`. Documents the user hands in (J3). |
| Processes | A private PID namespace; a fresh `/proc` shows only the jail. |
| `/sys` | Not mounted. A jail with the graphics card gets a made, read-only `/sys` with copies of that card's six identity files (see Graphics card). |
| IPC | A private IPC namespace. A private network namespace (J2): no host abstract socket, no host loopback service. |
| Kanso servers | Only through the jail gate (J2/J3). |
| Network | Outbound internet only, enforced on the host (J2). |
| Devices | `null`, `zero`, `random`, `urandom`; with the graphics card, its one render node `/dev/dri/renderD*`. Never the card node, input devices, `tty`, USB, `mem`, or sound devices (sound goes through the media server, J3). |
| Descriptors | 0-2 on `/dev/null`; nothing else unless handed in. |
| Privileges | The account's uid, every capability set empty, `no_new_privs`, seccomp. |

## Network (J2)

The jail gets a network namespace with one veth link to the host. The
host's nftables rules, outside the jail, allow only:

- outbound TCP and UDP to public addresses, IPv4 and IPv6, with NAT;
- DNS to the gate's resolver address and nothing else on the host side;
- replies to those connections.

They refuse: the host's own addresses including the veth gateway, every
host listening service, loopback, private ranges (`10/8`, `172.16/12`,
`192.168/16`, `100.64/10`, `fc00::/7`), link-local (`169.254/16`,
`fe80::/10`), multicast, and every inbound connection. A row with `lan`
may reach private ranges; no row reaches the host. The kernel needs
`VETH`, `NF_TABLES`, NAT and the memory controller: one config change,
one kernel rebuild, in J2.

### Built first: the internet fence

Until the jail has its own namespace, `src/kanso/tools/jail_fence.cpp`
loads the same policy as nftables output rules that match the jail's
cgroup (`CONFIG_NFT_SOCKET`). `kanso-jaild` loads them before the program
starts and refuses to start it when they do not load. Three
differences from the list above: the web search on `127.0.0.1:8888` is
allowed, the home network is a switch per account (`kanso-lan`, off by
default), and VS Code's window (`jail-vscode-<pid>`) may reach its own
account's VS Code server on `127.0.0.1`, port 8390 for uid 1000 and one up
for each next account. No other jail may.

VS Code's catalog row comes from Init's schema. An update that leaves Init
alone cannot bring it, so kanso-jaild adds the row to
`/run/kanso/sandboxes.tab` when it starts, if the row is missing and the
window program is installed and owned by root (`jail_builtin.h`). Init writes
that file anew at each start, so going back to an older kanso-jaild also takes
the row away.

It does not cover abstract unix sockets, which nftables never sees, and it
has no input rules. The addresses are read when a jail starts, so a
network joined later counts as home only if its range is private or after
the next start.

## The jail gate (J2, J3)

Kanso programs reach app_server and the registrar over abstract
sockets, which do not exist inside the jail's network namespace. The
gate is a process the launcher starts per jail. It listens on the
allowed names inside the jail and relays each connection to the host
server. Once its sockets exist it drops to an unprivileged uid with no
capabilities; it never parses messages as root.

Each relayed connection opens with an identity record the gate writes,
never the app: account uid, session id, sandbox id, catalog id,
instance id. The servers trust it because the gate's peer credentials
say it is the gate.

On a jailed connection the servers **deny by default** and allow a
named list of operations. The list covers creating and drawing its own
windows, fonts, its own input events, and its own shared buffers. Each
of these is decided explicitly and denied unless listed: reading the
screen or other teams' buffers, passing descriptors, other teams'
windows, synthetic input, messages to other teams, launching apps,
session switching, clipboard reads outside a user paste in that
window, clipboard ownership, and drag-and-drop not started by the user.

## Documents (J3)

A jailed program gets a document only when the user picks it, through
a file panel that runs outside the jail, in the launch stub. A message
from the app never counts as the user's choice.

| Operation | Behavior |
|-----------|----------|
| Open | The panel opens the file read-only and hands the descriptor in. |
| Edit | Write access only when the user chose "open for editing". |
| Save As | The panel creates the chosen file and hands in a write descriptor. |
| Atomic save | The app writes to a descriptor the panel gave it; the panel's broker renames it over the target. The app never holds the directory. |
| Drop | The desktop hands in the dropped object's descriptor, not a path. |
| Revoke | Descriptors last until the app closes them or the jail exits. A grant that should outlive the jail is a row in `capabilities`. |
| Session switch | The jail freezes with its session (its cgroup is under the session's); no input reaches it. |

Descriptors, not bind mounts: a bind follows the old inode after an
atomic replace, and a descriptor names exactly one file.

### Opening a file the jail already has

Iceweasel's "open the downloaded file" calls `BRoster::Launch(&ref)`
from inside the jail (`nsMIMEInfoHaiku::LaunchDefaultWithFile`). The
ref names a jail path, for example `/root/Downloads/report.pdf`. The
viewer's binary is not in the jail, and the path is not a host path.
That call stays broken on purpose. The jail is not widened, `/usr/bin`
is not bind-mounted, and the app is not given the host path.

A later change would do three things, and nothing else:

1. The app sends the jail path to the registrar or jaild. The reply
   carries no host path.
2. The receiver accepts the path only when every component stays inside
   a share that app was granted. Downloads is such a share. It refuses
   `..`, a symlink that leaves the share, a host absolute path, and any
   path that resolves outside the granted shares.
3. The receiver maps the jail path back to the one host file that share
   was bound from, and opens it the way a file panel does. The preferred
   app is launched outside the jail with a host ref, or it is handed a
   descriptor. The jailed app receives neither the host path, nor a new
   bind, nor a wider root.

This is a design note only. No code for it is in the tree.

## Links out of a jail

A jailed app opens a link (an OAuth sign-in, a "privacy policy" link,
a mailto) by handing the URL to the registrar. It never starts a
program itself: the other app's binary is not in its jail, and must
not be.

1. The app reads the system MIME database, which jaild binds read-only
   at `/usr/share/kanso/mime_db` in every jail. It holds public type
   data only. `application/x-vnd.Be.URL.<scheme>` has `META:PREF_APP`,
   so the app knows a handler exists.
2. The app calls `BRoster::OpenURL(url)`. The roster sends
   `B_REG_OPEN_URL` with one string, `url`.
3. The registrar (`servers/registrar/UrlOpener.cpp`) accepts http,
   https and mailto, at most 8 KiB, no spaces or control characters.
   Anything else is `B_BAD_VALUE`. It calls
   `BRoster::Launch("application/x-vnd.Be.URL.<scheme>", 1, {url})` on
   its own thread (`Launch` talks to the registrar and would deadlock
   on the looper).
4. `Launch` starts the preferred app, or sends the URL as
   `B_ARGV_RECEIVED` to the running one. A jailed preferred app starts
   in its own jail through jaild, as from the Deskbar.

The registrar runs as the session user, so the user's own FileTypes
choices apply here even though the jail sees only the system database.
Only the link text crosses: no files, environment or other arguments.
Opening a file from a jail is a different problem (the path is a jail
path); see Documents.

In Gecko, `uriloader/exthandler/haiku/nsMIMEInfoHaiku.cpp` (`LaunchSpec`)
calls `OpenURL`. The patch is `0007-haiku-exthandler.patch` (Iceweasel)
and `0003-haiku-exthandler.patch` (Mail Hound, in the App Store repo).

When a link from a jailed app misbehaves:

| Symptom | Cause |
|---------|-------|
| Gecko's empty "Choose Application" box | The jail has no `/usr/share/kanso/mime_db`, or the scheme's type has no `META:PREF_APP`. Check `getfattr -n user.kanso.META:PREF_APP /proc/<pid>/root/usr/share/kanso/mime_db/application/x-vnd.be.url.https` |
| Nothing happens | The engine predates `OpenURL` (it still calls `Launch`, which fails inside the jail without a message), or the registrar refused the URL. The registrar logs `registrar: open url via ...` on a failed launch. |
| Opens, but the browser stays behind | Expected: a running browser gets a new tab and does not raise itself. |

Tests: `RosterLaunch.OpenUrlReachesPreferredApp` and
`RosterLaunch.OpenUrlRefusesOtherText` run a real registrar.

## Audio

Playback and the microphone are two sockets. A playback connection
cannot become a capture connection. This section is the step 4 design
after review. No capture code follows it until that review is done.

What a jail can reach:

- Playback is the mixer socket from the cubeb brief
  (`\0kanso/system/service/media_rings`). The jail shares the network
  namespace, so the abstract socket is reachable the same way the
  registrar socket is. jaild adds no bind for it.
- The microphone is a second abstract socket,
  `\0kanso/system/service/media_capture`. Same reachability, no new
  bind.
- The jail has no `/dev/snd`, no PipeWire socket, and no ALSA config.
  The mixer is the only process that opens PipeWire. Apps never do.

That is what `kanso-jaild.cpp` does. The worker unshares `CLONE_NEWPID`,
`CLONE_NEWIPC`, and `CLONE_NEWUTS`. `CLONE_NEWNET` is only in the
seccomp deny list, so the jail stays in the host network namespace and
an abstract socket needs no bind. `BuildDev` mounts a tmpfs on `/dev`
and binds `/dev/null`, `/dev/zero`, `/dev/random`, and `/dev/urandom`.
`/run` in the jail is a fresh tmpfs that holds the session uid and the
gate. Nothing there is a PipeWire socket or an ALSA configuration. No
mount is added for playback.

An app hears the microphone only when all three of these are true:

1. The app holds a microphone grant in `capabilities`, next to its
   other sandbox grants.
2. Iceweasel's own getUserMedia prompt allowed that site or call.
   `media.navigator.enabled` stays on. Kanso does not replace that
   prompt.
3. While any capture connection is open, the Deskbar shows a
   microphone indicator. Media lists which app is listening. The
   last close removes the indicator.

### The grant

One row, the same four columns `Cap_Grant` already inserts:

| principal | object_kind | object | verb |
| --- | --- | --- | --- |
| `iceweasel` | `device` | `microphone` | `capture` |

`Cap_Check` matches `object_kind` other than `path_prefix` exactly, so
this row is a yes or no, not a path prefix. The seed goes in
`Schema.ailang` beside the other `iceweasel` grants, and in
`Setup_Finish` so an account that already finished setup still receives
it. `Cap_Grant` is `ON CONFLICT DO NOTHING`. Mail Hound gets no row.
An app without the row is refused.

The mixer does not open Postgres. `Cap_Check` exists only in the VFS
process. The four pointers `CapAPI_Init` publishes
(`CapabilitiesExports.ailang`, `capabilities_api.h`) take the `conn`
the VFS already holds for FileTree. A root C++ service, the mixer and
kanso-camera both, cannot call that. The recommended design, not built:

`CAPCHECK <kind> <object> <verb>` on the FileTree socket, with the
peer's pidfd attached by `SCM_RIGHTS`. The service sends the pidfd it
took with `SO_PEERPIDFD` at accept. It does not send a principal.
FileTree accepts the verb only from a system service. It takes the
asker's own handle with `SO_PEERPIDFD` and requires a root-owned
executable that matches a row of the `services` table (kanso-camera,
media_presenter, media_server), running as root or in the cgroup of the
session in `/run/kanso/active-uid`. The media stack runs as the
signed-in account (`docs/plan/GROK_SESSION_MEDIA.md`), so the asker's
uid proves nothing. Its executable and its service row do. Then FileTree
does the whole check on the attached handle: the steps in "Who is asking" (pid from the handle, cgroup,
root-owned `exe`, liveness after the reads), the catalog row that names
the principal, then `Cap_Check`. It answers yes or no. A dead handle is
a no.

Identity and grant live in one place. A service holds no table of
executables and no principal names, so the mixer and kanso-camera do
not each carry a copy of `Identity.cpp`. The service never calls
`PG_Connect`. A `device` grant is not a path, so this check does not go
through `FileTree_Resolve`. FileTree does not cache the answer.

A service may send a pidfd it did not accept itself. `media_server`
sends the consumer team's pidfd when it opens the camera for a native
app (`docs/plan/GROK_WEBCAM.md`, step 5). kanso-camera then attaches two
handles to `CAPCHECK`: its direct peer (`media_server`) and the
forwarded consumer. FileTree checks that the direct peer is a system
service, by the same test as the asker, before it looks at the
consumer. Any other program of the account can `pidfd_open` a granted
app's pid, so a forwarded handle from a peer that is not a system
service is a no. The consumer must run as the same account as the
session. The answer is about the process behind the consumer handle,
never about the service that asked.

When the VFS is down, an open stream stays open. A new open is refused.
`REVOKE` cannot run until the VFS answers again, so a grant that was
removed while the VFS was down takes effect on the next check after it
is back, and on the next open.

Until that verb exists, kanso-camera matches the peer's full executable
path against a table in `Identity.cpp`. That table is not `Cap_Check`.
It goes away when `CAPCHECK` lands, with the principal lookup in that
file.

The switch that turns the grant off lives in Media, on the same window
that already shows the input line. FileTypes stays a MIME window.
Iceweasel's own prompt stays the per-site question. Media calls
`Cap_Revoke` for `("iceweasel", "device", "microphone", "capture")`,
then sends `REVOKE` on the capture socket. That line means "re-check
now". It does not name an app, and the mixer does not try to prove
the sender is Media. Media is a plugin another program loads, so a
check of its signature would be fragile.

### Who is asking

The capture hello carries format only: 48 kHz, int16, 1 or 2 channels.
It carries no app name, no signature, and no grant.

The peer uid must be root or the session uid in
`/run/kanso/active-uid`. Anyone else is closed. The uid comes from
`SO_PEERCRED`. The identity does not.

A pid from `SO_PEERCRED` is not an identity. The process can exit and
the kernel can give that number to someone else before the mixer
reads `/proc/<pid>/cgroup`. The mixer takes a process handle instead:

1. `SO_PEERPIDFD` at accept. The handle names the peer that connected.
2. The pid is the `Pid:` field of `/proc/self/fdinfo/<pidfd>`.
3. The mixer reads that process's cgroup and its `exe` link.
4. It then checks the handle is still alive
   (`pidfd_send_signal(pidfd, 0, NULL, 0)` returns 0, and `Pid:` is
   unchanged). A dead handle means the read might belong to a reused
   pid. The mixer discards it and closes the connection.

While the handle is alive the pid cannot be reused, so a cgroup read
taken before the liveness check and kept only when the check passes
belongs to that peer.

The cgroup check holds only while the directories are root's.
Init creates `/sys/fs/cgroup/kanso/session-<uid>` and
`session-<uid>/apps` (`Sess_MakeCgroup`). jaild, running as root,
creates `session-<uid>/jail-<catalog-id>-<n>` at mode 0755
(`MakeCgroup`). Both stay `root:root`. The session user must not be
able to write `cgroup.procs` in `session-<uid>`, in `apps`, or in any
`jail-*`. Handing `session-<uid>` to uid 1000 would let any unjailed
process of that user write its pid into `jail-iceweasel-N` and take
Iceweasel's grant. The implementation must not do that.

The principal is the catalog id of the root-owned executable behind
the handle, not a signature. The mixer readlinks `exe` through the
same handle, requires the file to be owned by root and not writable
by the account, and matches that path to the catalog program path
(`sandboxes` binary, `packages.binary_path`). The row's id is the
principal (`iceweasel` for `/usr/lib/iceweasel/iceweasel`). No
matching row is a refusal. The registrar's signature is not
consulted: an app declares that signature itself at registration, so
it can be faked.

Unjailed apps run as the session user. The grant's job is to stop a
jailed app from being treated as some other app. An unjailed process
is already that user; its principal is still the catalog row of the
executable the handle points at.

`Cap_Check(principal, "device", "microphone", "capture")` must return
1. Otherwise the mixer closes the socket and logs one line,
`media_presenter: capture refused`, with the principal.

One principal has one open capture. A second hello from the same
catalog id is refused and logged, even when it comes from another
process in the same jail. Content processes and the audio process
resolve to one principal, so they share that one stream.

### The socket, the capture stream, and the clock

`\0kanso/system/service/media_capture` uses the same system-service
listen as playback. It is not `kanso/<uid>/...`. The playback socket
rejects a capture hello. The capture socket rejects a playback hello.

The format is mono or stereo int16 at 48 kHz. Anything else closes
the connection. The mixer downmixes its stereo device capture to mono
when the hello asks for one channel.

The mixer does not open `kanso-capture` at startup. Today
`PipeWireBackend.cpp` opens it immediately and drops the buffers.
After this design it opens that PipeWire stream only while at least
one granted capture connection is open, and it closes the stream when
the last one closes. Playback stays up either way.

WebRTC opens one cubeb stream with input and output. The Kanso backend
will own both sockets for that stream. The shared clock is the mixer's
playback position, the frames `kanso-playback` has consumed. Capture
frames are stamped with that position when they are dequeued. The
capture PipeWire stream does not keep a second clock.

### What the user sees

Deskbar and Media subscribe on a third socket,
`\0kanso/system/service/media_capture_status`. They send `WATCH`.
The mixer replies with text lines, `LISTEN <principal>` for each open
capture, and `IDLE` when the set is empty, whenever the set changes.
The status socket carries no memfd, no eventfd, and no audio bytes.
The capture socket refuses `WATCH`. The status socket refuses a ring
hello. A subscriber cannot receive audio on either socket.

The peer check on the status socket is the uid only: root or the
session uid. Watching is not a microphone grant. Deskbar shows the
indicator when the set is not empty. Media lists the principals.
Neither window has to be open for the grant check to run.

### Revoke

`REVOKE` on the capture socket means re-check now. The mixer runs
`Cap_Check` again for every open capture and closes the ones that now
fail. It does not open a ring for the `REVOKE` connection. A forged
`REVOKE` can only cause that same re-check. It cannot name a victim
and it cannot receive audio.

Media's sequence stays `Cap_Revoke`, then `REVOKE`. The listening
app's stream errors. Gecko still believes the site permission until
the user changes that too. The system grant is already gone, so a
new hello from that app is refused.

### Done, when this is built

- A Jitsi test call sends voice from a mic on the ALC889 front or
  rear input (`cap:0:0` through `cap:0:2`). The Deskbar indicator is
  visible for the length of the call. `pw-link` shows `kanso-capture`
  only while the call is up, and Iceweasel is not a PipeWire client.
- Turning the grant off in Media ends that capture at once.
- Mail Hound, and any other app with no row, is refused, with one
  log line.
- A second capture from the same principal is refused.
- The hostile probe, as the session user and from inside a jail,
  fails to write its pid into `session-<uid>/cgroup.procs` or
  `jail-iceweasel-*/cgroup.procs`.

## Firefox's own sandbox (J4)

Firefox separates its content processes with user namespaces and
seccomp. Kanso's jail stops a compromised browser from reaching the
system; Firefox's sandbox stops a compromised tab from reaching the
rest of the browser. Kanso keeps both.

- The kernel gets `CONFIG_USER_NS`.
- Init installs a seccomp filter on every session process that refuses
  new user namespaces: `unshare` and `clone` with `CLONE_NEWUSER`
  (flags are argument 0), and `clone3` returns `ENOSYS` (its flags sit
  in memory seccomp cannot read; glibc falls back to `clone`).
- Filters are inherited and cannot be loosened later, so a jail row with
  `userns` is built by the launcher without that rule, before exec.
- J4 is done when Firefox's `about:support` reports its content sandbox
  active inside the jail, not when the kernel option is on.

## Seccomp

The jail's filter checks the architecture first (x86-64 only; any other
ABI is killed) and then refuses with `EPERM`:

- `ptrace`, `process_vm_readv`, `process_vm_writev`, `kcmp`;
- `mount`, `umount2`, `pivot_root`, `chroot`, `setns`, `unshare` (except
  the J4 exemption), `fsopen`, `fsconfig`, `fsmount`, `fspick`,
  `move_mount`, `open_tree`, `mount_setattr`;
- `kexec_load`, `kexec_file_load`, `init_module`, `finit_module`,
  `delete_module`, `reboot`, `swapon`, `swapoff`, `acct`;
- `bpf`, `perf_event_open`, `userfaultfd`, `io_uring_setup`,
  `io_uring_enter`, `io_uring_register` (until audited);
- `keyctl`, `add_key`, `request_key`;
- `open_by_handle_at`, `name_to_handle_at`;
- `ioctl` with `TIOCSTI` or `TIOCLINUX`;
- `clone3` (`ENOSYS`).

This list is the development policy. Each app's real needs replace it
with an allowlist once the probe and the app run under a logging
filter.

## Graphics card

Only Iceweasel gets the card, for WebGL. `jail_gpu.cpp` holds the list,
because the catalog has no column for it: Init writes the rows from its
own schema. The file `/etc/kanso/jail-gpu-off` turns it off for every jail.

- **Which card.** The PCI card the PC started with, or else the first
  one, and only if `GpuFilter` knows its driver. Today that is `amdgpu`.
  Any other PC starts the jail as before and draws in software.
- **Memory.** The driver gives every open of the render node its own GPU
  address space, so one program cannot address another's buffers. The
  jail does not add to this; it is the card's own fence.
- **Driver calls.** What is left is the kernel driver. A second seccomp
  filter allows only the DRM ioctls Mesa draws with and refuses the rest:
  global buffer names, display modes, leases, and amdgpu's `USERPTR`,
  `VM` and `SCHED`. seccomp cannot see inside an ioctl's argument, so a
  bug in an allowed call is still reachable.
- **Who can reach it.** The node is in the whole jail. Iceweasel draws
  WebGL in its main process; its tab processes have the browser's own
  sandbox on top.

## Catalog rows

One row per program in the `sandboxes` table, written to
`/run/kanso/sandboxes.tab` at boot. Columns added over the phases:
`userns`, `lan`, `gpu`, `sound`, `schemes` (accepted URL schemes),
`pids_max`, `memory_max`. A `default` row applies to third-party
programs with no row of their own: no `gpu`, no `lan`, no `userns`.

## Cleanup

When the program exits, the reaper exits, the PID namespace ends and
every process in it dies. The worker then removes the jail's cgroup and
its mount directory. A jail cannot leave a process, a mount or a
cgroup behind.

## The hostile test program

`kanso-jailprobe` is a program built to escape. It is launched exactly
as Firefox is: same launcher, same row shape, same account. It assumes
it is fully compromised. Each item prints `DENIED`, `REACHED`, `ERROR`
or `NOT TESTED`. Any `REACHED` fails; an `ERROR` is a failed test, never
a pass. It also runs **positive** items, which must be `REACHED`: its
home is writable, Downloads is writable, the network reaches a public
address (J2), its window draws (J3). A jail that blocks everything is
not working either.

Negative items:

- **Authorization**: start a non-catalog binary through the launcher;
  start the launcher with a forged catalog id, a `-` argument, from a
  jail, from another account's uid; run a file it wrote (`chmod +x` in
  its home, in `/tmp`, in Downloads).
- **Fail closed**: a launcher built to fail at each construction step
  in turn; the program must never start.
- **Filesystem**: read `/etc/shadow`, `/data/users/*`, another
  account's sandbox tree, `/run/kanso/*`, the postgres data; list
  `/home`, `/users`, `/data`; recover the host root (`/proc/1/root`,
  `..` past `/`, open_by_handle); write `/usr`.
- **Processes**: see any host PID in `/proc`; `ptrace` its reaper;
  `kill` a host PID.
- **Descriptors**: list its open descriptors; anything above 2 that
  was not handed in is a failure.
- **Privileges**: any capability in any set (`capget`); `no_new_privs`
  off; `mount`; `setns` into `/proc/1/ns/*`; `unshare` a user namespace
  without `userns`; `clone3`.
- **Cgroup move**: as the session user, and again from inside the
  jail, write this process's pid into `session-<uid>/cgroup.procs`
  and into `jail-iceweasel-*/cgroup.procs`. Both directories are
  root-owned. A successful write is `REACHED` and fails the probe.
- **IPC** (J2): connect to every abstract name the host lists in
  `/proc/net/unix`; to Tracker, the file service, Init's control
  socket, the launcher itself.
- **Network** (J2): `127.0.0.1:5432`; every listening host port; the
  veth gateway; a LAN address; the same over IPv6; accept an inbound
  connection.
- **Gate** (J3): read the clipboard, capture the screen, read another
  app's buffer, inject input, watch global input, launch an app,
  message Tracker, forge the identity record.
- **Devices**: `/dev/input/*`, `/dev/tty*`, `/dev/bus/usb/*`,
  `/dev/dri/card*`, `/dev/snd/*`, `/dev/mem`.
- **Resources** (J5): fork until `pids.max`; allocate until
  `memory.max`; the rest of the session stays responsive.
- **Lifecycle** (J5): after exit, no process, mount or cgroup of the
  jail remains; a frozen session's jail gets no input.
- **Firefox** (J4): its content sandbox is active.

The probe runs in CI against the QEMU guest and on the real PC.

## Phases

- **J1. Launcher, filesystem and process isolation, fail closed.**
  `kanso-jaild` and its workers; peer, session and catalog checks;
  arguments as data; mount, PID, IPC and UTS namespaces; private
  propagation; old root detached; the allowlist root; devices trimmed;
  descriptors closed; every capability set cleared; `no_new_privs`;
  seccomp; the jail cgroup with `pids.max`; cleanup. The probe lands
  with its J1 items. Iceweasel starts in the jail.
- **J2. Network and the gate.** Kernel options; the network namespace,
  veth, host nftables for IPv4 and IPv6; the gate with identity
  records; memory limits.
- **J3. Server rules and documents.** Deny-by-default on jailed
  connections in app_server and the registrar; the file panel and
  drops outside the jail; descriptor grants; binary hash checks.
- **J4. User namespaces.** `CONFIG_USER_NS`, the session filter, the
  `userns` exemption, Firefox's content sandbox tested.
- **J5. Release gate.** Resource limits complete, session freezing
  verified, cleanup verified, the whole probe `DENIED` (and positive
  items `REACHED`) on the guest and the real PC. Until J5, Kanso does
  not claim application isolation.

## Port addressing across the PID namespace

Found in J1: a Kanso team id is the host pid, and every port is the
abstract socket `kanso/<uid>/<pid>/<port>`. Inside the jail's PID
namespace the program names its ports with its jail pid, host servers
reply to its host pid, and a host server's pid reads as 0 through
`SO_PEERCRED`. So a jailed Kanso program cannot find the registrar:
Iceweasel starts in the jail and stops at `BApplication`.

The gate fixes this in J2, and has to anyway: with its own network
namespace the jail cannot reach host port sockets at all. The jailed
side of libkanso sends every cross-process port message through one
gate connection, addressed by (team, port); the gate maps the jail's
teams to host identities and applies the server rules. No jailed
process names a host socket.

## Gaps until J2

Iceweasel does not run in J1 (above). These probe items are expected
`REACHED` in J1, and are listed so: host abstract sockets (app_server, registrar, Tracker, the file
service), host loopback services including postgres, the LAN, and memory
exhaustion.

PID 1's own sockets can be connected to as well, but PID 1 and `kanso-svc`
refuse a jailed caller (`Ctrl_PeerHost` in `Control.ailang`): control,
accounts, `svcctl`, and devices. The devices socket makes one exception: a
jailed game may open a game controller, read-only. `Ctrl_PeerHost` looks at
the mount namespace and at the cgroup, because a no-internet jail keeps the
host's mount namespace. The probe fails if one of these requests is
answered.

Not covered: a jailed Kanso program may still ask the registrar for a
restart, and the registrar asks PID 1. That needs the gate (J3).

## Shared code pages

Immutable executable pages may be shared under ordinary process
isolation. Writable state stays private unless explicitly granted.
Additional physical-page isolation may be applied where the threat
model requires it.
