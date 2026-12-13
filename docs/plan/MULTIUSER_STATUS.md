# Multi-user and VFS: where things stand (2026-12-13)

A parking note. It records what works, how it is built, and what is
missing, so the next person starts from here and not from the code.

## What works

Tested in the QEMU dev guest on 2026-12-12 with three accounts (admin,
bob, sara):

- Each account signs in to its own desktop, running as its own Linux
  uid.
- The administrator creates, deletes and changes passwords for accounts
  in the Users window. Each account changes its own password there.
- Suspend, then wake to the lock screen.
- **Switch user.** The lock screen takes any account's name and
  password. The owner's name unlocks; another name freezes the current
  desktop and opens that account's desktop, starting it on first use.
  Switching back thaws the first desktop exactly as it was left.
- Switch user is reachable from the lock screen, from the Deskbar
  (Shutdown… → Switch user) and from the account name at the left of the
  Deskbar tray.

## How it is built

**Accounts.** Each row in `users` has a `unix_uid`, from 1000 up.
PID 1 writes `/etc/passwd` and `/etc/group` from the table (`Pw_Sync`)
and the PostgreSQL peer map (`Pw_PgIdent`), so a process running as uid
N connects to the database as that account's role. Account changes go
through `kanso-accounts`, which PID 1 runs as root on the
`@kanso/init/accounts` socket for the administrator or the signed-in
account; PID 1 then refreshes passwd and the peer map.

**Two kinds of kanso-svc.** One machine daemon
(`KANSO_SVC_SCOPE=machine`) runs the services that are not `@session`:
network, sound, media, mounts. One session daemon per signed-in account
(`KANSO_SVC_SCOPE=session`) runs registrar, app_server, input_server,
Tracker, Deskbar and first_login as that account.

**Session table** (`init/Sessions.ailang`). One row per signed-in
account: uid, name, console (VT), daemon pid, restarts, state (active or
frozen), file connection, the display file PID 1 keeps while the session
is set aside, and the cgroup path. One row is active at a time.

**Devices** (`init/DeviceBroker.ailang`). The session's processes do
not open device nodes. They ask PID 1 on `@kanso/init/devices`, which
opens the DRM card, the input event nodes and the session's console and
passes the open file back. PID 1 keeps the DRM file, because on Linux
6.6 only the opener or root can set and drop DRM master, and keeps a
copy of each input file so it can revoke it.

**Switching** (`Init_SwitchTo` in `init/Init.ailang`):

1. The lock screen moves the console to a spare VT; the desktop releases
   the display; PID 1 drops DRM master.
2. PID 1 checks the password for the name typed.
3. Set aside: revoke the current session's input files (`EVIOCREVOKE`,
   so the frozen desktop reads nothing the next account types), keep its
   DRM file in its row, freeze its cgroup
   (`/sys/fs/cgroup/kanso/session-<uid>/cgroup.freeze`).
4. Bring back an existing session: thaw it, set master on its DRM file,
   switch to its VT. app_server reopens its input devices when a read
   returns `ENODEV`.
5. Or start a new session on the lock VT: open its file connection,
   write `/run/kanso/active-uid`, start its session daemon in a new
   cgroup.

If a new session fails to start, the previous one comes back and is
locked again at once.

**File service.** PID 1 serves `@kanso/filetree` with one PostgreSQL
connection per session, as that account's role; row security decides
what each account sees.

## Known gaps

- **Machine services follow the active session.** Sound, media and
  mount services answer whichever session is on screen. A frozen
  session's connections to them are not checked.
- **No sign-out of one session.** A session ends only at shutdown.
  There is no "log out" that ends one desktop and keeps the others.
- **No "who's here" list.** The lock screen does not show which accounts
  have a session; the user types the name.
- **Shutdown with a frozen session** thaws it before stopping
  (`Sess_ThawAll`), but has not been tested.
- **Hibernate** is parked until the real PC (whole-machine, and it
  would write frozen sessions to swap in plaintext).
- **Real hardware**: all of this has run only in QEMU.
- **App settings are not kept.** A session's `HOME` is `/users/<name>`,
  which lives only in the VFS; the rootfs has no such directory. Settings
  an app writes through `B_USER_SETTINGS` (Deskbar's position, for one)
  fail to save and are gone at the next sign-in. They are kept once apps
  reach the home folder through the file service.

## VFS status

Phase 1 (folders, attributes, queries, package tables), the AILang half
of Phase 2 (roles, row security, capabilities, visibility), the libkanso
file backend and the sandbox jail are on main (`fe2aec1`, `69a6381`).
The `vfs-m` branch holds the original chunk commits. See
`docs/plan/lanes/vfs/VFS-PLAN.md`.

Phase 3 (encryption, TPM, per-user keys) is deferred by decision until
Phase 2 is tested and the apps are ported
(`docs/plan/lanes/vfs/VFS-PHASE-3-ENCRYPTION.md` on `vfs-m`).

Packages on the VFS are designed in `PACKAGES.md` (PKG-002) and the
G40 lane; neither is built yet.
