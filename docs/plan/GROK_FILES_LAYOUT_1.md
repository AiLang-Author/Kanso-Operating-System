# Grok brief: the desktop shows System and Home (layout changes 1 and 2)

The design is `docs/plan/FILES_LAYOUT_STUDY.md`, read it first. The owner
decided:

- The names are **System**, **Home** and **Shared with everyone**.
- Changes 1 and 2 come first, and they are this brief.
- Changes 3 and 4 (the Shared link and badge, Open/Save favorites) are a
  later brief. Do not start them here.
- Non-admin accounts still see the System icon. Leave that as it is.

## What the desktop shows today, and why

Today the desktop shows `rootfs`, `users` and `shared`:

- `rootfs` is the root ext4. Its label comes from
  `BR2_TARGET_ROOTFS_EXT2_LABEL="rootfs"`, and `desktop_volume_name()`
  (`libs/libkanso/fs/volume.cpp`) keeps any real label.
- `users` and `shared` are FileTree's two FUSE mounts. They pass every
  filter in `classify_desktop_volumes()`, and they are named after the
  last part of their path.
- FileTree also has a virtual volume (`vfs_node_dev()`, fstype
  `filetree` in the classifier, named "Kanso" by
  `VfsVolumeClassify.FiletreeRootIsADesktopDisk`). Find out whether it
  shows anywhere today. It must not show as a second disk after this
  brief.

## Change 1: the system disk is "System"

1. The volume whose mount point is `/` is named **System** on the
   desktop, in the file manager and in Open/Save. This holds whatever its
   label is: `rootfs` on systems already installed, the new label, or
   empty.
   - Make this change in `desktop_volume_name()`. Keep its rule for
     other volumes: a real label is kept, otherwise the last part of the
     path.
   - Update the comment above it.
2. Change the image's label to `Kanso`
   (`BR2_TARGET_ROOTFS_EXT2_LABEL` in
   `config/buildroot/configs/kanso_qemu_x86_64_defconfig`). Another OS
   that sees the disk shows that name. Kanso itself shows System.
3. `DriveSetup` and anything that shows the raw label keep showing it.
   Only the desktop-facing name changes.

## Change 2: FileTree's mounts are not disks, and Home is on the desktop

1. **Hide FileTree's mounts.** In `classify_desktop_volumes()`, the
   FUSE mounts of FileTree (`/users`, `/shared`, `/sandboxes`) are never
   desktop disks.
   - Recognise them by mount point and FileTree's FUSE fstype or source
     (`kanso-files`). Read the real mountinfo row in the VM. Do not use
     a name check in the file manager.
   - The virtual FileTree volume does not show as its own disk either.
     Check how `/users` paths report their device (`vfs_node_dev`), so
     the file manager still opens them normally.
   - Update the tests in `libs/libkanso/fs/tests/VfsVolumeTest.cpp` to
     the new rule, and add one test per hidden mount.
2. **The Home link.** Add a desktop link named **Home** that points at
   `/users/<account>`.
   - Add a first-login script,
     `src/kanso/data/first_login/home_link.sh`. Model it on
     `os_installer.sh`, which already puts the "OS Installer" link on
     the desktop.
   - The link gets the home-folder icon. Use the same attributes Haiku
     gives a home link, or set `BEOS:ICON` from the home folder's icon.
3. **First login runs new scripts for existing accounts.** Today
   `scripts/kanso-first-login.sh` writes one marker and stops at once
   when it is present. So a new script never runs for an account that
   already signed in.
   - Change the runner to one marker per script: an attribute
     `kanso:first_login:<script name>` on the same marker file.
   - Each script runs once per account, and the runner records it after
     that script succeeds.
   - When the old marker exists, the two scripts that existed then
     (`default_deskbar_items.sh`, `os_installer.sh`) count as done.
   - A user who deletes the Home link does not get it back: the
     script's marker stays.
4. The file manager's places menus (the Go menu, Deskbar's places, if it
   has one) list Home first. Find where those lists are built in
   `kits/tracker` and `apps/deskbar`, and add only Home there in this
   brief.

## Checks

Each check needs a screenshot. Do them on a fresh image and on the dev VM
upgraded from today's build. The dev VM's admin account has already
signed in.

- The desktop shows: System, Home, OS Installer (live USB only), Trash.
  There is no `rootfs`, `users` or `shared` icon.
- Double-clicking Home opens `/users/admin` in one step.
- In the dev VM, after upgrading and signing in again, the Home link
  appears once.
- Delete the Home link and sign in again: it does not come back.
- Sign in as a second account: it gets its own Home, pointing at its
  own folder.
- A file manager window on `/users/admin` still shows files, moves to
  Trash, and opens files. The 3be8686 desktop events still work: drag a
  file to the Trash and its icon leaves at once.
- Terminal: `ls /users`, `ls /shared` and `cd ~` are unchanged.
- `ctest --test-dir build -R "L5_Fs|Vfs"` passes.
- `scripts/kanso-app-smoke.sh` passes for the file manager and Deskbar.

## Rules

- Work on main only. Stage named files only.
- Commit as Ailang-author, bob@pop-os.lan, with no AI trailer.
- Do not touch `src/haiku-upstream`, `src/linux-upstream` or
  `docs/plan/lanes/vfs/*`.
- No FileTree security change. This brief changes names, icons and
  links only.
- Another lane (GROK_FILE_VIEW_EVENTS) is editing
  `libs/libkanso/fs/node_monitor.cpp` and `vfs_session.cpp`. This brief
  touches `volume.cpp`. Pull before each commit.
- Do not live-patch the PC.
