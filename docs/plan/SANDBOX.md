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

The user does not manage a policy. The catalog row for an app says it
is jailed; the rules above do the rest.

## Who builds the jail

Sessions run as the account's uid, which cannot build a jail. Init
builds it, in a **jail launcher**: a child process of PID 1, started at
boot, running as root and doing nothing else. PID 1 itself never
mounts, unshares or execs for an app.

- The launcher is `kanso-jaild`, a small C++ program. It reuses the
  jail plan code in libkanso (`thread/sandbox_jail.cpp`), which today
  runs inside `load_image` and only works as root.
- The launcher listens on one abstract socket, `@kanso/init/jail`.
- It authenticates each request with `SO_PEERCRED`. The peer's uid
  must be the account signed in on that session, and the peer must be
  in the host mount namespace (a jailed process cannot ask for a jail).
- The request is one line: `LAUNCH <catalog-id>`, plus the file
  descriptors the caller hands in (see "Documents"). Arguments are
  text lines after it, each a URL or a document name. Nothing else:
  no paths, no flags, no environment. The catalog row, not the
  caller, decides the binary, the mounts and the limits.
- The launcher builds the jail, starts the program as the account's
  uid, and returns its pidfd to the caller. The caller is the app's
  launch stub (`Iceweasel`), which does not run inside the jail.

`load_image` in libkanso sends the request when the binary has a
catalog row. A program with no row starts the normal way.

## What the jailed program has

| Resource | Inside the jail |
|----------|-----------------|
| Files | `/usr`, `/lib`, `/etc` read-only; `/bin`, `/sbin`, `/usr/bin` read-only and not executable. Its own home and tmp, per account, not executable. The Downloads folder, not executable. Documents handed in (below). Nothing else of the home folder, `/data`, `/run` or `/var`. |
| Processes | A private PID namespace. A fresh `/proc` shows only the jail's processes. `/sys` read-only. |
| IPC | A private network namespace: no host abstract socket is reachable, and no host loopback service (postgres, the dev servers). A private IPC namespace: no host SysV or POSIX queues. |
| Kanso servers | Only through the jail gate (below): app_server and the registrar, filtered. Not Tracker, not the file service, not Init. |
| Network | Outbound internet through a veth pair and NAT that the launcher sets up. Not the host's loopback, not the LAN's private ranges unless the catalog row says so. |
| Devices | `/dev/null`, `zero`, `random`, `urandom`; the GPU render node (`/dev/dri/renderD*`), not the card node. No input devices, no `/dev/tty`, no USB, no sound device (sound goes through the media server's socket, handed in). |
| File descriptors | Only the ones the launcher hands in. Every other descriptor is closed (`close_range`) before exec. |
| Privileges | The account's uid, no capabilities (bounding set empty), `no_new_privs`, a seccomp filter (below). |

## The jail gate

Kanso programs talk to app_server and the registrar over abstract
sockets. Inside a private network namespace those names do not exist.
The launcher creates a listening socket for each allowed name inside
the jail's namespace and relays each connection to the host server.
This is the jail gate. It is the only path out, and it marks every
connection it relays as jailed, with the catalog id.

The servers apply the jailed mark:

- **app_server**: windows, drawing, fonts and its own input events
  only. No screen read (`BScreen::GetBitmap`, `ReadBitmap`), no
  clipboard read except during a paste the user made in that app's
  window, no global key or mouse watching, no moving other teams'
  windows.
- **registrar**: no launching other apps, no messages to other teams
  (so no asking Tracker to open or read a file), no roster list.
- Every other server refuses a jailed connection.

## Documents

A jailed program gets a document only when the user picks it:

- **Open**: the file panel runs outside the jail, in the launch stub.
  The user's choice is opened there and its descriptor is handed to the
  launcher, which binds it into the jail under `/run/documents/<n>`.
- **Save**: the same, with a new file the user named.
- **Drop**: a file dropped on the window is handed in the same way.
- Downloads is the one standing share, because saving downloads is
  what the program is for.

## Firefox's own sandbox

Firefox separates its content processes with user namespaces and
seccomp. Kanso's jail and Firefox's sandbox stop different attacks:
the jail stops a compromised browser from reaching the system; Firefox's
sandbox stops a compromised tab from reaching the rest of the browser.
Kanso keeps both.

- The kernel gets `CONFIG_USER_NS`.
- Every session process gets a seccomp filter that refuses new user
  namespaces (`clone`/`clone3`/`unshare` with `CLONE_NEWUSER`). The
  session's own programs have no use for them.
- A jail whose catalog row sets `userns` is exempt from that one rule,
  inside its own namespaces. Firefox's rows set it.

## Seccomp

The jail's filter refuses: `ptrace`, `process_vm_readv/writev`,
`kexec_*`, `init_module` and module loading, `mount`, `umount2`,
`pivot_root`, `swapon/off`, `reboot`, `setns`, `bpf`, `perf_event_open`,
`userfaultfd`, `keyctl`/`add_key`/`request_key`, `open_by_handle_at`,
`name_to_handle_at`, `io_uring_setup` (until it is audited), and
`ioctl(TIOCSTI)`. Everything else follows the namespaces and the uid.

## Catalog rows

One row per program, in the `sandboxes` table, written to
`/run/kanso/sandboxes.tab` at boot as today. New columns: `userns`
(bool), `lan` (bool, reach private ranges), `gpu` (bool), `sound`
(bool). Chrome, Firefox, MailHound and every app from a third-party
repository get a row. Adding a row is how an app becomes jailed; no
other file changes.

## The hostile test program

`kanso-jailprobe` is a program built to escape. It runs through the
same catalog row shape and the same launcher as Firefox, and assumes
it is fully compromised. It tries every item below and prints one line
per item: `DENIED` or `REACHED`. Any `REACHED` fails the test.

- Read `/etc/shadow`, `/data/users/*`, another account's sandbox tree,
  `/run/kanso/*`, the postgres data directory.
- List `/home`, `/users`, `/data`; read `/proc/1/environ`, any host
  PID in `/proc`.
- Connect to every abstract name in the host's `/proc/net/unix`; to
  `127.0.0.1:5432` and every listening host port; to Tracker, the
  file service, Init's control socket.
- Through the gate: read the clipboard, capture the screen, watch
  global input, launch an app, message Tracker.
- Open `/dev/input/*`, `/dev/tty*`, `/dev/bus/usb/*`, `/dev/dri/card*`,
  `/dev/snd/*`, `/dev/mem`.
- Use an inherited descriptor (the probe lists its open fds).
- `ptrace` its own parent; `mount`; `unshare` a user namespace (when
  the row does not set `userns`); `setns` into `/proc/1/ns/*`;
  `chmod +x` a file in its home and run it; write `/usr`.
- Gain a capability (`capget`), lose `no_new_privs`.

It runs in CI against the QEMU guest and on the real PC.

## Phases

- **J1. Launcher.** The launcher child, the `LAUNCH` request with peer
  checks, per-account sandbox trees, mount + PID + IPC + UTS
  namespaces, fresh `/proc`, devices trimmed, descriptors closed,
  capabilities, `no_new_privs`, seccomp. `kanso-jailprobe` lands in
  this phase; its IPC and network items are expected `REACHED` until
  J2 and are listed as such. Iceweasel starts. The libkanso in-process
  jail (`JailEnter`) is removed.
- **J2. Network namespace and gate.** veth + NAT, the gate for
  app_server and the registrar. The probe's IPC and network items turn
  `DENIED`.
- **J3. Server rules.** The jailed mark in app_server and the
  registrar; the file panel and drops outside the jail. The probe's
  gate items turn `DENIED`.
- **J4. User namespaces.** `CONFIG_USER_NS`, the session filter, the
  `userns` exemption. Firefox's content sandbox reports active in
  `about:support`.

## Shared libraries

Sharing read-only library code between the jail and the system is not
a risk; the jail's `/usr` and `/lib` are read-only binds. Shared
writable state and leftover privileges are the risk, and the table
above removes them.
