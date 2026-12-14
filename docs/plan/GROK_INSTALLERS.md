# Brief for Grok: the application installer and the OS installer

Two jobs, in this order. Work on `main` in `~/kanso-wt/main`. Read `CLAUDE.md`
first. Its rules apply, especially "DEV MODE bypasses FileTree".

## Job 1: installing an application publishes its menu entry

### Where things stand (commit ea14fd3)
- Deskbar no longer reads its menu folders. It asks FileTree once (the `APPS`
  verb, `init/FileTreeServe.ailang` `FtSrv_DoApps`). The answer is PG's
  `applications` table (`vfs/Schema.ailang`):
  `section, name, path, signature, icon BYTEA (HVIF), origin`.
- Init owns the `origin = 'system'` rows. It reloads them each boot from
  `/usr/share/kanso/deskbar/applications.tab` (`init/AppList.ailang`), which
  the stage step writes (`scripts/kanso-deskbar-links.sh`).
- Signature and icon come from the program's attributes `user.kanso.BEOS:APP_SIG`
  and `user.kanso.BEOS:ICON`. Each value starts with a 4-byte type code, then the
  bytes. `kanso-bootattrs` puts these on at boot.
- `vfs/Install.ailang` (`Inst_Publish`, `Inst_Remove`, `Inst_CanLaunch`) records
  packages and launch grants. Only tests call it. KansoDepot installs nothing real.

### What to build
1. An install path that a person can run. KansoDepot, or a command, asks PID 1;
   PID 1 runs the work as root. Use the account gate's pattern
   (`init/AccountGate.ailang` + a root helper on the connection, as
   `init/Accounts.ailang` does). Take only the signed-in account. Decide in
   the helper, never from what the caller says, who it is.
2. On install, write the package's `applications` rows with
   `origin = '<package name>'`. Take the signature and icon from the installed
   binary's attributes, as `AppList_Load` does. On removal, delete that
   package's rows. Never touch `origin = 'system'` rows.
3. After any change to `applications`, bump FileTree's change counter so
   running Deskbars drop their kept answer:
   `/run/kanso/filetree.gen` (`init/FileTreeNotice.ailang`, `FtG_Mark` and
   `FtG_Flush`). Slot 0 belongs to PID 1's socket server; slot 1 to the
   kernel view. If the writer is not PID 1, add a narrow PID 1 request that
   bumps slot 0. Do not hand the page to other processes.
4. Launch scope stays in `Install.ailang` and `capabilities`.
   `applications` is a catalog only. Do not add ACL columns to it.

### Security rules (the user's words, still in force)
- "Installing an application is not permission to access everything."
- "everything must use the VFS". Apps reach documents through FileTree only.
- "Never silently weaken isolation to make an application launch."
- "Do not introduce a general-purpose container manager or additional
  policy framework."
- Do not open postgres from libkanso. Do not put an in-process VFS backend in Tracker.

### Tests
- Extend `init/tests/run_ftk_tests.sh`. It already loads a list and checks
  `APPS`: a package's row stays, and a stale system row goes.
- Add these checks: install adds rows with the package's origin and icon;
  remove deletes only those rows; the counter moves; a second account can't
  install for the first.

## Job 2: the OS installer works again

- `scripts/kanso-install.sh` (guest: `/usr/sbin/kanso-install`) copies the
  running system to a disk. `--check` is the default. `--apply` writes only
  when `/etc/kanso/image-kind` is `usb` or `installed`.
- Its end-to-end test is the install step in `scripts/kanso-hw-qemu.sh`.
- The script has not changed since the rename (7ec966c). Since then these
  have moved:
  - `/data` holds the accounts, the PG cluster, `/data/users/<name>` and
    `/data/kanso/dev/`.
  - Homes are FileTree's kernel view: `/users`, `/shared`, FUSE, PID 1's child.
  - Init loads the application list at boot.
- Find what an installed disk is missing, or what it copies that it should
  not. For example: a live FUSE mount, `/run`, the dev-mode marker, the
  `kanso.dev` command line.
- An installed system must boot without `kanso.dev` and without
  `/data/kanso/dev/*`. An installed disk is not a dev machine.
- Never write a host disk. Use QEMU only, with a scratch drive.
- Ask before you boot a guest. Leave the guests other sessions run alone.

## How to work
- Dev loop: `scripts/kanso-dev.sh --no-tests build push` (guest SSH 2223).
- A new `/sbin/init` needs a guest reboot. Ask first.
- Host tests: `ctest --test-dir build`. There are 3 known failures:
  `init_syscalls`, `init_lane`, `MOUNT.ProbeFilesystemImages`.
  `CodecPlugin.H264StaysYuv` sometimes fails under `-j8`; rerun it alone.
- AILang functions take at most 6 inputs. There is no `\t` escape: write byte 9.
- Code style:
  - One function per operation.
  - Files around 2000 lines.
  - No library shell-outs.
  - Comments state what is, in affirmative language.
- Commits:
  - Author and committer `Ailang-author` / `bob@pop-os.lan`.
  - No co-author trailer.
  - Stage named files only.
  - Do not push. The user decides.
