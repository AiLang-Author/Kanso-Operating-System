# Study: how files and folders look to a user

Status: decided 2026-12-19. Names: **System**, **Home**, **Shared with
everyone**. Changes 1 and 2 first, as one brief; 3 and 4 after. Still open:
whether non-admin accounts see the System icon.

Scope: names, icons and starting points that a user sees in the desktop,
the file manager, and the Open and Save windows. Out of scope:

- FileTree's storage, gate and security.
- What is under `/users` and `/shared`, and who may see it.
- Terminal paths.

It fits with `TRACKER_RENAME_STUDY.md`. Both make the file manager speak
plainly. Do the two in the same few builds.

## What a new user sees today

What a new user sees today, from the d58050f test image:

- **Three disk icons on the desktop: `rootfs`, `users`, `shared`.**
  - `rootfs` is the system disk. The name is the ext4 label Buildroot
    writes (`BR2_TARGET_ROOTFS_EXT2_LABEL="rootfs"`). libkanso's
    `desktop_volume_name()` keeps any real label, so it shows as is.
  - `users` and `shared` are FileTree's two mounts (FUSE, `kanso-files`).
    They have no label, so `desktop_volume_name()` names them after the
    last part of the path. They show as disks because
    `BPoseView::AddVolumePoses()` shows every persistent volume.
- **`users` is a dead end.** It holds every account's home, but an account
  can open only its own (FileTree denies the rest). Reaching your
  documents takes three steps (users → admin → Documents), and the first
  step shows names you cannot open.
- **The same folder names in two places.** Your home and Shared both
  have Documents, Downloads, Music, Pictures and Videos
  (FILETREE_KERNEL_VIEW.md, Homes). A window titled "Documents" does not
  say which one it is.
- **Open and Save windows** start from the same tree and show the same
  disks. They inherit all of the above.
- **Your home has no direct path from the desktop.**

None of this is wrong under the hood. The tree is right. It is shown with
Linux and storage names instead of a person's words.

## Principles

1. **Start where the person's things are.** Home is one click away
   everywhere: the desktop, the file manager, and Open and Save.
2. **Name things by what they are for.** Use "Home", "Shared with
   everyone" and "System", not mount points or filesystem labels.
3. **Never show a door that cannot open.** Other accounts' homes are not
   listed in normal views.
4. **Same name, different place, different look.** Shared folders carry
   a visible mark.
5. **Terminal and agents keep the real paths.** `/users/<name>` and
   `/shared` do not move. Only the presentation changes.

## Proposed changes

### 1. The system disk is "System"

- Change `BR2_TARGET_ROOTFS_EXT2_LABEL` from `rootfs` to `Kanso` in
  `config/buildroot/configs/kanso_qemu_x86_64_defconfig`. Linux allows 16
  characters.
- Systems already installed keep the label `rootfs`, so
  `desktop_volume_name()` treats `rootfs` on `/` as empty, which gives
  "Kanso".
- The name shown is a question below: "Kanso" (what the code does today
  for an empty label) or "System". I suggest "System": it says what it is,
  and the OS name is already on the sign-in screen and in the About box.
- Admin only: the question below is whether non-admin accounts see the
  System icon at all. They can browse it read-only today.

### 2. "Home" in place of "users"

- Do not show the `/users` mount as a disk on the desktop, in the file
  manager's disk list, or in Open and Save.
  - The narrowest place to do this is libkanso's volume list
    (`libs/libkanso/fs/volume.cpp`): mark the FileTree mounts so
    `BPoseView::AddVolumePoses()` and the volume menus skip them.
  - Do not use a name-based exception in Tracker.
- Add a **Home** icon on the desktop. It is a link that the first-login
  script puts in `~/Desktop`, pointing at `/users/<name>`, with the
  home-folder icon. It shows the account name under it, or "Home" (a
  question below).
  - A link the user can delete or move is the Haiku way. Nothing in the
    file manager is special-cased.
  - Add it to `src/kanso/data/first_login/`, which already runs once per
    account.
  - For accounts that already exist, the first-login script checks for
    the link and adds it once. Record that it did, so a user who deleted
    the link does not get it back.
- The file manager's Go menu and Deskbar's places menu, where they list
  places, list Home first.

### 3. "Shared with everyone" in place of "shared"

- Do not show the `/shared` mount as a disk either, for the same reason
  and in the same place.
- Add a desktop link named **Shared with everyone** (a question below:
  or "Public"), in the same first-login step, with a distinct icon: a
  folder with a group or people badge.
- Inside Shared, the five folders get the same badge, so a window on
  `/shared/Documents` never looks like your Documents.
  - One way is a folder-icon attribute set once by `kanso-bootattrs`, the
    way directory attributes are set today
    (`src/kanso/data/directory_attrs`).
- Window titles for anything under `/shared` read "Documents (Shared)".
  - That is one rule in the file manager's title code: a path under the
    shared root gets the suffix.
  - It is the only path rule in the file manager, and it lives in a
    single function.

### 4. Open and Save windows start at home and list places

- The default folder is Home, unless the app passes its own.
  - Check: `BFilePanel` should already start at home. Confirm that it
    does on Kanso and does not start at `/`.
- The places list is the file panel's Favorites menu
  (`kits/tracker/FilePanelPriv.cpp`). Seed it at first login with: Home,
  Desktop, Documents, Downloads, Shared with everyone.
  - Disks follow, but not FileTree's mounts, because of change 2.
  - Seeding uses the same settings files the menu already reads. No new
    mechanism.
- Saving into `/shared` (in Save) shows the same Shared badge and title
  suffix. Nobody saves to a shared folder without seeing that they are.

### 5. The `/users` parent stays reachable for those who need it

- Terminal, `cd /users` and agents are unchanged.
- In the file manager, typing `/users` in a location field still opens
  it. It lists only your own home, as FileTree already decides. Nothing
  else hides it.

## Where each change lives

| Change | Files |
|---|---|
| Root label | `config/buildroot/configs/kanso_qemu_x86_64_defconfig`; `libs/libkanso/fs/volume.cpp` (`desktop_volume_name`) |
| Hide FileTree mounts as disks | `libs/libkanso/fs/volume.cpp` (volume list or flags); check `kits/tracker/PoseView.cpp` `AddVolumePoses` and `DirMenu.cpp` pick it up |
| Home and Shared links, seeded favorites | `src/kanso/data/first_login/` (new script), `scripts/kanso-first-login.sh` |
| Shared badge icons | `src/kanso/data/directory_attrs`, `scripts/kanso-bootattrs.sh`, one new icon |
| "(Shared)" in titles | the file manager's window title function in `kits/tracker` (find it: `ContainerWindow.cpp`) |
| Non-admin System icon (if chosen) | `kits/tracker/DesktopPoseView.cpp` or the volume flags, keyed on the admin group |

Rough size: two or three Grok briefs. Changes 1 and 2 are first. They give
the biggest visible gain, and they are small.

## Checks when done

Each check needs a screenshot from a fresh image and one from a system
upgraded from d58050f:

- The desktop shows System, Home (or the account name), Shared with
  everyone, and Trash. There is no `rootfs`, `users` or `shared` icon.
- Double-clicking Home opens `/users/<name>` in one step.
- Open and Save in StyledEdit and in a ported app start at Home. The
  Favorites menu lists the five places.
- `/shared/Documents` has the Shared badge, and its window title says
  "Documents (Shared)". Your own Documents does not.
- A second account sees only its own Home. There is no list of other
  accounts anywhere in the UI.
- An existing account gets the links once. Delete the Home link and sign
  in again: it does not come back.
- Terminal: `ls /users`, `ls /shared` and `cd ~` are unchanged.
- FileTree's probe results (FILETREE_KERNEL_VIEW.md, K5) are unchanged.
  Run them.
- `scripts/kanso-app-smoke.sh` passes for the file manager, Deskbar and
  StyledEdit.

## Open questions for the owner

1. **The system disk's name:** "System" or "Kanso"?
2. **Non-admin accounts:** should they see the System icon?
3. **The Home icon's name:** "Home" or the account's name?
4. **The shared folder's name:** "Shared with everyone", "Shared" or
   "Public"?
5. **Where to start:** changes 1 and 2 first, then 3 and 4 (my
   suggestion)? Or all in one build together with the File Manager
   rename?
