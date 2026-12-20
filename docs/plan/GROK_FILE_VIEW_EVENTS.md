# Grok brief: file manager views keep up with changes

## Where things stand

FileTree holds `/users` and `/shared`. Kanso apps change files there
through FileTree's socket, and inotify on the kernel view never sees
those changes.

Commit 3be8686 (`libs/libkanso/fs/node_monitor.cpp`) changed how
document folders are watched:

- They are no longer inotify watches.
- The watcher thread reads FileTree's change counter
  (`/run/kanso/filetree.gen`) every 250 ms.
- When the counter moves, each watched document folder is listed again
  (`vfs_list_path`). The difference becomes `B_ENTRY_CREATED`,
  `B_ENTRY_REMOVED` and `B_ENTRY_MOVED`, with moves paired by node.
- A watched document node also gets a size check (`B_STAT_CHANGED`).

Checked in the dev VM: a file dragged to the Trash now leaves the
desktop at once.

Commit b5cba2c makes Empty Trash remove the `.trashinfo` of every file
it deleted. It is built, but it has not been tried through the menu yet.

What is still wrong, as the owner sees it:

1. **Thumbnails of screenshots and images are hit or miss.**
2. **New files are not confirmed to appear on the desktop by
   themselves.** A file copied into `~/Desktop` got no pose-location
   attribute. That may only be because windows covered the spot. Check
   it.
3. **Every file shows "Modified Jan 1, 1970".**
4. **Print Screen** works only when a Kanso window has focus. With
   LibreOffice in front, the screenshot tool ran but saved nothing.

## Part A: attribute changes reach the watchers

**The cause of item 1.** In `kits/tracker/Thumbnails.cpp`, a worker
thread makes the thumbnail, then writes `Media:Thumbnail` (WebP) and
`Media:Thumbnail:CreationTime`. It does not refresh the icon itself; it
relies on the node monitor (`B_ATTR_CHANGED`, see the comment above
`kUpdateThumbnail`). On Kanso, no `B_ATTR_CHANGED` ever arrives for a
document node. So the icon redraws only when something else happens.

**The fix, in libkanso:**

- When `vfs_session_write_attr` or `vfs_session_remove_attr` succeeds,
  tell the node monitor in the same process.
- The node monitor sends `B_ATTR_CHANGED` to the listeners on that node,
  with the attribute name in `"attr"` and the cause `B_ATTR_CHANGED`
  (or `B_ATTR_REMOVED`).
  - Haiku's `PoseView.cpp` checks the name: `kAttrThumbnail` refreshes
    the icon.
  - Send it only to listeners with `B_WATCH_ATTR`.
- Use one small entry point, for example
  `kanso::fs::note_local_attr(dev, ino, name, cause)` in
  `node_monitor.cpp`, called from `vfs_session.cpp` after the reply.
- Hold no lock across the call. Today the lock order is `gLock`, then
  `gRpc`; never take `gLock` while holding `gRpc`.

This covers the file manager's own thumbnail writes, which is the common
case, with no server change. Attribute writes by *other* processes are
not covered. Note that limit in the header comment of `node_monitor.cpp`.
A later step can add them through FileTree.

**Check:** take a screenshot onto the desktop. Its thumbnail shows
within a second, ten times in a row. Then do the same in an icon-view
window of `~/Pictures`.

## Part B: are thumbnails made and stored?

In the dev VM, `listattr` on the screenshots in the home folder shows
`BEOS:TYPE`, `Media:Width` and `Media:Height`, but no `Media:Thumbnail`.
The WebP translator is installed
(`/usr/lib/kanso/add-ons/Translators/WebPTranslator`).

Find out which of these it is:

- Thumbnails are made only at some icon sizes. Haiku skips them for
  mini icons and list view. If so, that is fine. Confirm it in icon view
  at 32, 48 and 64.
- The WebP translation fails on Kanso. Log the `Translate()` status
  once.
- The attribute write fails, for example on a size limit for FileTree
  attributes. A 128×128 WebP is a few KB. Log the `WriteAttr` result once.

Fix the real cause. If a thumbnail is never stored, every redraw
rebuilds it from the full image, and that is the "lazy" part.

**Check:** after a thumbnail shows, `listattr` lists `Media:Thumbnail`.
Close and reopen the folder, and the thumbnail shows at once. It must
not be rebuilt: add a debug counter, and remove it again before the
commit.

## Part C: new files appear on the desktop

`emit_doc_created` sends `B_ENTRY_CREATED` (device, directory, node,
name) for document folders. Confirm the desktop (`DesktopPoseView`)
watches `~/Desktop` through this path, and that a pose appears.

**Check:**

1. Close all windows.
2. Run `copyattr -d /users/admin/screenshot6.png /users/admin/Desktop/x.png`
   as admin.
3. An icon appears on the desktop within a second, without a restart.
4. Do the same with a file saved from StyledEdit, and one made with
   `touch` in Terminal (the kernel-view path).

## Part D: modification times

Every file in a list view shows "Jan 1, 1970". FileTree's `files` table
has `created_at` and `modified_at`. The socket's STAT reply, or
`fill_node_stat` in `vfs_session.cpp`, does not pass them through. It may
also be that the server never sets `modified_at` on a write.

- Pass the times through, so `st_mtime` and `st_ctime` are right.
- Make the server set `modified_at` when a file is written.
- The kernel view (FUSE GETATTR) should give the same times.

**Check:**

- A list view shows real dates.
- Saving a file changes its date.
- `ls -l` in Terminal agrees with the file manager.
- The VFS test suite passes: `ctest --test-dir build -R "L5_Fs|Vfs"`.

## Part E: Print Screen everywhere

`kits/interface/Window.cpp` handles the Print key inside each `BWindow`.
An app that takes keys itself (LibreOffice) eats the key.

- Move the shortcut to where every key passes: input_server or
  app_server. Keep the same modifiers: plain = the CLI, Option = area,
  Ctrl = clipboard, Shift = silent. Then remove it from `BWindow`, so
  it never fires twice.
- Find out why the run with LibreOffice in front wrote the settings file
  but saved no image. Maybe it captured while LibreOffice held a grab?
- For accounts that have no saved choice yet, the default save folder
  stays Desktop (the app's default already). Do not change saved
  choices.

**Check:** Print Screen with LibreOffice, Iceweasel, Terminal and the
desktop in front each saves exactly one image to the chosen folder.

## Also check

- Empty Trash (b5cba2c) through the menu:
  1. Put two files in the Trash.
  2. Empty it.
  3. `Trash/files` and `Trash/info` are both empty.
  4. Cancel an empty halfway: the records of files that are left stay.

## How to test

- The dev VM is `~/kanso-vm/run.sh`: SSH on 2223, the monitor at
  `~/kanso-vm/mon.sock`. Sign in as admin with the password `password`.
- Push builds with `scripts/kanso-dev.sh`.
- Prove each check with a screenshot or command output.

## Rules

- Work on main only. Stage named files only.
- Commit as Ailang-author, bob@pop-os.lan, with no AI trailer.
- No new daemons, and no library shell-outs.
- One function per operation. Keep files around 2000 lines:
  `node_monitor.cpp` is about 1260 now.
- Do not touch `src/haiku-upstream`, `src/linux-upstream` or
  `docs/plan/lanes/vfs/*`.
- Never bypass FileTree. Events must not carry names a reader could not
  list: Part A notices are in-process only, about nodes that process
  just wrote.
- Do not live-patch the PC. The owner rebuilds and installs.
