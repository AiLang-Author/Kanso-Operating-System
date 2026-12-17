# Brief: USB and removable volumes, kernel-guarded

Decided 2026-12-16: removable drives are guarded by the kernel (owner and
mode), not served through FileTree. A FileTree passthrough can come later.
Already done in e705a4b: ntfs3 and exFAT built in, FAT names UTF-8, and
every partition on the system disk is skipped. Read
`src/kanso/servers/mount/` first.

## 1. Where volumes mount

- `/run/kanso/volumes/<uid>/<label>`, not `/media`.
- `/run/kanso/volumes` is root:root 0755. `/run/kanso/volumes/<uid>` is
  owned by that user, mode 0700. That folder is the gate: no other account
  can enter it, whatever the filesystem.
- `<uid>` is the signed-in user, from `/run/kanso/active-uid`.
- Keep `MountPointFor`'s label cleaning and the `-<dev>` suffix for
  duplicate names.

## 2. Mount options

Always `MS_NOSUID|MS_NODEV|MS_NOEXEC`. Programs do not run from a stick;
apps come from the depot, signed.

| Filesystem | Data |
|---|---|
| vfat | `uid=<uid>,gid=<gid>,fmask=0077,dmask=0077,iocharset=utf8,shortname=mixed` |
| exfat | `uid=<uid>,gid=<gid>,fmask=0077,dmask=0077,iocharset=utf8` |
| ntfs3 | `uid=<uid>,gid=<gid>,umask=077` |
| ext4 and other Unix filesystems | none; the 0700 parent does the guarding |

Read-only devices and optical discs stay `ro`.

## 3. Dirty volumes

If ntfs3 or exFAT refuses read-write because the volume is dirty (Windows
fast startup or hibernation), mount it read-only and tell the user once:
"<label> was not shut down cleanly in Windows; it is read-only." Nothing
runs fsck.

## 4. Sessions and eject

- A volume belongs to the uid active when it was mounted.
- When another user switches in, it stays mounted and they cannot enter it.
- When its owner signs out, it is unmounted.
- Eject (the existing `UnmountRequested`): `sync`, unmount, remove the
  folder.
- Pulled out without Eject: `MNT_DETACH` on the remove uevent, and say so
  once.

## 5. Jails

Nothing binds `/run/kanso/volumes` into a jail. Check
`/proc/<iceweasel pid>/root/run` has no `kanso/volumes`. A jailed app gets
a file from a stick only through the open panel. Check whether the panel's
grant path handles a non-VFS file; if it does not, report it. Do not widen
the jail.

## 6. Tracker

The stick shows on the Desktop as a volume icon named by its label, and in
the Mount menu, with Open and Eject. Check that `next_dev` /
`BVolumeRoster` list mounts under `/run/kanso/volumes` with the right name
and icon. Eject goes to mount_server.

## 7. Tests

- `MountScanTest`: the option strings per filesystem and the mount path.
- On the PC, after the user reboots onto the e705a4b kernel:
  - the SanDisk (NTFS, no partition table) appears on admin's Desktop and
    opens; an mp4 on it plays in MediaPlayer
  - Eject removes the icon and the mount
  - grok cannot list `/run/kanso/volumes/1000`
  - the boot partition and sda2 are never mounted

## Rules

One function per operation. Commit as Ailang-author (bob@pop-os.lan), no
co-author trailer, stage named files only, don't push. Stop for review
after step 2.
