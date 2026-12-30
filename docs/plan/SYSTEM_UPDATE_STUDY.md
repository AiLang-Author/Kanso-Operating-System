# Study: system updates for Kanso

Status: proposal for the owner to decide. Nothing here is built yet.
Date: 2026-12-27.

## The short version

Today a Kanso machine changes version in one of two ways. You reinstall it,
or someone copies files over the running system by hand. The R4.1 update of
the PC changed 2,035 files and added 1,165 with rsync. It worked, but nothing
checked it, nothing could undo it, and the Start menu broke afterwards with
no clear cause. A clean reinstall then took most of a day.

This study proposes a real update system with five parts:

1. **Release trains.** The whole OS gets one name and one number, for
   example "Kanso 2027.1, update 3". Every system file and every
   preinstalled app belongs to that version together.
2. **A signed release manifest.** One file lists everything in the release
   and the checksum of each part. Only the owner signs it.
3. **The system as one read-only image file.** The machine boots the image
   the same way the live ISO already does. Everything that belongs to the
   user or the machine sits beside it, on the same disk, in one place.
4. **Try once, then commit.** A new image boots once on trial. If it comes
   up healthy it becomes the default. If it fails, the next start runs the
   old image, which was never touched.
5. **Delivery through the App Store.** The store server, the download code
   and the signing key already exist. The update is one more thing the store
   hands out.

The owner decides the open questions at the end. The recommended answers
are marked.

## What exists today

These are the facts the design builds on.

| Piece | Where | What it does now |
|---|---|---|
| Store catalog | `https://kansoos.com/api/depot/v1/packages?os_version=<channel>&arch=x86_64`, fetched by `src/kanso/tools/kpac/transaction.cpp` | Lists packages for one OS version. HTTPS only, with a low-speed timeout (72c43477) |
| Channel | `/etc/kanso/depot-channel`, default `2026.4` | Picks the catalog. The same string is `kanso_base` |
| `kanso_base` | `docs/plan/KPAC.md`, "Names and versions" | Every package requires `kanso_base >= 2026.4`. The image provides it (`write-base-provides.sh`) |
| Package signing | `kpac sign`, Ed25519, key id `kanso-packages-2026`, public key in the image at `/usr/share/kanso/keys/` | The helper refuses an unsigned or badly signed package |
| Publishing | `App-Store-Scripts-Tools-Packager/kpac-publish.sh` (store repo) | rsyncs signed `.kpac` files to `/opt/kansovcs/static/depot/2026.4/x86_64/` on the server and rescans the catalog |
| Package install | `kpac install / update / remove` | One package at a time. Each install is one database transaction; files become blobs in `/data/blobs` |
| Preinstalled apps | `src/kanso/data/image-kpacs`, `/usr/share/kanso/image-kpacs.versions` | Iceweasel, Mail Hound and MediaWerks ship signed inside the image and are seeded at boot |
| Release build | `scripts/kanso-release.sh <name>` | Writes the ISO, the USB image, `SHA256SUMS` and `COMMIT`. `BUILD_ID` is the commit |
| System image | `~/kanso-br/images/rootfs.squashfs`, 612 MiB | The live ISO boots it read-only |
| Live boot | `src/kanso/live/init.c` (437 lines, static C, no shell) | Finds the disc, mounts the squashfs read-only, lays a tmpfs over it, switches root |
| Installed boot | `scripts/kanso-install.sh` | BIOS: GRUB core with an embedded config, no menu. UEFI: the kernel's EFI stub, with a boot entry made by `efibootmgr`. No `grub.cfg` or `grubenv` on the ESP |
| Boot partition | ESP, 128 MiB | Holds `bzImage` (20 MB), `EFI/BOOT/BOOTX64.EFI` (the same 20 MB) and `microcode.cpio` (12 MB) |
| Kernel | Linux 6.6.18, 202 loadable modules (66 MB) plus 454 MB of firmware | The modules must match the kernel that booted |
| Database schema | `src/kanso/vfs/Schema.ailang` | Runs at every boot with `CREATE ... IF NOT EXISTS` and `ADD COLUMN IF NOT EXISTS`. There is no schema version number |
| Accounts | `src/kanso/init/Passwd.ailang` | PID 1 rewrites the account lines (uid 1000-59999) from the database at every boot and keeps every other line |

### Problems the R4.1 PC update showed

- **System user ids moved.** R4.1 added a `named` user at uid 100. That
  pushed `pipewire` from 100 to 101 and `postgres` from 101 to 102. A
  restored database owned by the old uid will not start until it is
  re-owned. A system account's number has to stay fixed forever.
- **Files copied over a running system.** Programs that were running kept
  the old libraries in memory. Nothing knew which version each file was.
- **No undo.** The backup folder made a manual undo possible. Nothing could
  undo it without a person.
- **Machine settings live in boot files that an update rewrites.** The PC's
  `libata.force=3.0G` is in the GRUB core. A new image written over the
  boot partition drops it.
- **Every USB image has the same partition ids.** A machine installed by
  copying the image shares its root id with every Kanso stick. The
  installer gives each disk its own ids, so an update must never put the
  image's fixed ids back.

## Goals

- One name for the whole OS version, shown to the user in one place.
- An update is complete or it did not happen. A power cut at any moment
  leaves a machine that starts.
- A bad update undoes itself on the next start, with no menu and no typing.
- The user can go back to the previous version from Settings.
- Only the owner can sign a release. A machine refuses anything else.
- The system files cannot change while the machine runs. That also keeps
  apps away from them ("the less the browser can get at the better").
- User files, accounts, settings and installed apps survive every update.
- The same mechanism serves fresh installs, so the installer gets simpler.

## Not goals

- A package manager for the base system. The base stays one image, as
  `docs/plan/KPAC.md` already decided.
- A container manager or a new policy framework.
- Encryption or LUKS.
- A visible boot menu.
- Updating the QEMU dev image. `kanso-dev.sh` keeps pushing files into a
  writable dev guest.

## Part 1: release trains

A **train** is a line of releases that share one base: one kernel series,
one toolchain (GCC 13 for 2027), one database major version, and one
`kanso_base`. A train is named `YEAR.N`, for example `2027.1`.

An **update** is one numbered release on that train: `2027.1.0`, `2027.1.1`,
and so on. Updates within a train only add things or fix them. Anything that
breaks the base, such as a new PostgreSQL major version, a new GCC major
version, or a schema change that removes data, starts a new train.

How this maps to what exists:

| Today | With trains |
|---|---|
| `kanso_base 2026.4` | `kanso_base 2027.1`. Store packages keep `requires kanso_base >= ...` |
| Channel `2026.4` in `/etc/kanso/depot-channel` | Channel is the train name |
| Depot folder `depot/2026.4/x86_64/` | `depot/2027.1/x86_64/` for packages, plus `depot/2027.1/releases/` for system images |
| `VERSION_ID`, `BUILD_ID` in os-release | `VERSION_ID=2027.1`, new `KANSO_UPDATE=3`, `BUILD_ID` stays the commit |
| Release names "V1 Beta R4.1" | "Kanso 2027.1 update 3". The beta and alpha labels stay in the notes |

Apps keep their own upstream versions (Iceweasel 153.5.15, MediaWerks
9.11.0.1). Those show in the App Store and the About boxes. The user sees
one system version.

## Part 2: the release manifest

One small text file per update, published beside the image, for example
`depot/2027.1/releases/2027.1.3.manifest`:

```
kanso-release 1
train 2027.1
update 3
build f00dcafe1234
min-update 0
image root.squashfs 641675264 sha256:<64 hex>
kernel bzImage 20669440 sha256:<64 hex>
initrd init.cpio 900000 sha256:<64 hex>
microcode microcode.cpio 12617216 sha256:<64 hex>
package iceweasel 153.5.15 sha256:<64 hex>
package mailhound 160.0 sha256:<64 hex>
package mediawerks 9.11.0.1 sha256:<64 hex>
schema 41
```

The Ed25519 signature goes in a separate `.sig` file beside it. The checks
work the same way as `kpac verify --key`: the public key is in the image,
and a missing or bad signature means stop.

- **`package` lines** are the release set: the apps every machine gets.
  They are the same list as `src/kanso/data/image-kpacs`. Apps a user
  installed from the store are not in the manifest; see Part 6.
- **`min-update`** is the oldest update that may install this one directly.
  A machine older than that installs the updates in between first.
- **`schema`** is a new schema number (see Part 6).

The owner signs the manifest with a script like `kpac-sign.sh`, run by the
owner. The same key works; see open question 2. The publish script uploads
the image, kernel, initrd, manifest and signature, then rescans.
`scripts/kanso-release.sh` writes the unsigned manifest as one more output,
next to `SHA256SUMS`.

## Part 3: the system as a read-only image file

### Choices

**A. Two root partitions (classic A/B).** The update writes the unused
partition, then switches.
- Good: well known.
- Bad: every existing machine has one root that fills the disk and holds
  `/data`. Changing that means shrinking the filesystem from a stick. Each
  slot is a fixed size picked at install time. The image is still a
  writable ext4 that apps could change at run time.

**B. Image files on the data disk (recommended).** The system is the
squashfs file the live ISO already boots, stored as a file on the machine's
one big partition. A small boot program, grown from `src/kanso/live/init.c`,
mounts the chosen image read-only and puts the machine's own folders in
place.
- Good: no repartitioning. Existing machines move over with one update.
  Two images take about 1.3 GB, and the disk keeps all its other space. The
  system cannot be changed while it runs. The installer just copies one file
  and makes one folder. The live ISO and installed machines boot the same
  image the same way.
- Bad: needs a small initrd on installed machines. Today only the live ISO
  has one. The places where state lives have to be clearly separated
  (below), which is work, but it is the same work the V5 folder cleanup
  already plans.

**C. Copy files in place with a backup folder.** This is what happened with
R4.1.
- Bad: not complete-or-nothing, no automatic undo. Keep it only as an
  emergency repair tool.

The rest of this study assumes B.

### Disk layout with B

The partition table stays what `kanso-install.sh` writes today: BIOS boot,
ESP, and one big ext4 partition. The big partition becomes the **state
partition**. Everything mutable lives under one folder, `/data`, so the
state partition has one top-level folder:

```
/data/
  system/              # the updater's own folder, and nothing else
    2027.1.2.squashfs  # previous image, kept for going back
    2027.1.3.squashfs  # current image
    current            # text: 2027.1.3
    previous           # text: 2027.1.2
    manifests/         # signed manifests of the kept images
    packages/          # kpac files of the kept images' release sets
    boot-args          # this machine's extra kernel args (libata.force=3.0G)
  etc/                 # the machine's own files from /etc (list below)
  var/                 # logs; PostgreSQL in var/lib/pgsql
  root/                # root's home
  blobs/ users/ kanso/ sandboxes/   # as today
```

The boot program does this:

1. Mount the state partition read-write. It is found by `root=PARTUUID=`,
   as today.
2. Read `/data/system/current`, check that the image's size matches the
   manifest, and loop-mount it read-only as the new root.
3. Bind `/data` to `/data`, `/data/var` to `/var` and `/data/root` to
   `/root`.
4. Put `/etc` together (below).
5. Switch root and run `/sbin/init`. That is AOS Init, unchanged.

There is no overlay over the whole system. A writable layer over `/usr`
would let changes build up across updates and break "complete or nothing".

### What stays mutable in /etc

The image ships `/etc`. A short list of files belongs to the machine and
lives in `/data/etc`; the boot program binds each one over the image's
copy:

| File | Why it is the machine's |
|---|---|
| `shadow` | root's lock state (account passwords live in PostgreSQL) |
| `hostname` | the machine's name |
| `dropbear/` | host keys, so SSH clients keep trusting the machine |
| `kanso/ssh-mode`, `root/.ssh/authorized_keys` | SSH setting and keys |
| `kanso/network/` | wired and Wi-Fi settings |
| `kanso/depot-channel` | the train this machine follows |
| `localtime`, `timezone` | the time zone set in Time preferences |

`passwd` and `group` are **not** on the list. The image provides the system
lines, and PID 1 adds the account lines from the database at every boot, as
`Passwd.ailang` does today. A stored copy would hide new system accounts in
a new image, which is the R4.1 uid problem again.

Anything that writes to `/etc` outside this list starts failing, because the
image is read-only. That is good: it finds writes that should not happen.
Phase 2 starts with a sweep of `/etc` writers in `src/kanso` and
`config/buildroot`.

### Fixed system user ids

Every system account gets a fixed uid and gid in the buildroot users table,
and a check in `scripts/kanso-release-check.py` fails a build whose numbers
moved. The numbers R4.1 ships today become the fixed ones: `named` 100,
`pipewire` 101, `postgres` 102, `searxng` 103. This is needed even without
the rest of this study. It goes in first.

## Part 4: choosing the image at boot, trial and commit

The user does not want a menu, so the firmware path picks the image
silently. Each image has its own kernel on the ESP, because the 202 kernel
modules inside the image must match the kernel. The 128 MiB ESP holds two
kernels, two EFI copies and the microcode: about 92 MB.

**BIOS (GRUB core, embedded config).** The embedded config gets a few lines
of GRUB script. The core needs the `test` module added:

```
search --no-floppy --file --set=root /bzImage-a
if [ -f /trial-b ]; then linux /bzImage-b root=PARTUUID=<state> kanso.image=b kanso.trial=1 <boot-args>
elif [ -f /use-b ]; then linux /bzImage-b root=PARTUUID=<state> kanso.image=b <boot-args>
else linux /bzImage-a root=PARTUUID=<state> kanso.image=a <boot-args>
fi
```

(plus the same for the other image, and `initrd /microcode.cpio /init-<x>.cpio`).
It prints nothing and shows no menu. GRUB cannot write to FAT, so the boot
program removes `/trial-b` from the ESP as soon as it starts. If the trial
hangs or crashes and the user presses reset, the file is gone and the old
image starts.

**UEFI (EFI stub).** Two boot entries, "Kanso A" and "Kanso B", made with
`efibootmgr` the way the installer does it now. A trial sets `BootNext`,
which the firmware uses for one start only. Commit changes `BootOrder`.

**Health check and commit.** A trial boot commits when Init has seen:
PostgreSQL up, the schema step done, app_server drawing, and the login
screen shown. Init then calls the update helper, which writes `/use-b` (or
changes `BootOrder`) and updates `current` and `previous`. An update that
never reaches the login screen never becomes the default.

**Going back.** Settings offers "Go back to update 2". That is the same
switch in the other direction, and it also starts with a trial boot.

**Machine boot args.** The helper builds the GRUB core and the EFI entries
each time, and adds `/data/system/boot-args`. The PC's `libata.force=3.0G`
moves there and survives updates. The helper builds the core exactly the way
`kanso-install.sh` does. On 2026-12-27 a rebuild on the PC came out byte for
byte the same as the shipped core, so this is safe to automate.

## Part 5: download and apply

The update helper is privileged, like the kpac helper. It asks for the admin
password ("root and admin are the same thing"). The flow:

1. **Check.** Fetch the manifest and signature for the machine's train over
   HTTPS, with the same `https_get` and timeouts kpac uses. Verify the
   signature. Compare the update number with `KANSO_UPDATE`.
2. **Download.** Into `/data/system/incoming/`, with resume (HTTP Range), so
   a 650 MB download survives a dropped link. Check each file's sha256
   against the manifest.
3. **Stage.** Move the files to their final names: the image into
   `/data/system/`, the kernel and initrd onto the ESP as the unused slot's
   files, and the release-set kpacs into `/data/system/packages/`. The
   running image's files are never touched.
4. **Arm.** Write the trial marker (BIOS) or `BootNext` (UEFI). Tell the
   user "Restart to finish the update".
5. **Trial boot and commit** as in Part 4.
6. **Clean up.** After commit, delete images older than `previous`.

A power cut in steps 1-3 leaves files in `incoming` or an unused slot, which
the next check removes. A power cut in step 4 or 5 starts the old image.
Nothing writes over the running image.

The UI goes in the App Store app as an "Updates" page, so system updates and
app updates sit in one place. The page shows the version, the size, and
"Restart to update". It never restarts on its own.

## Part 6: the database, apps and user data across updates

**Schema.** Today the schema step only adds things, and that keeps working.
Two rules make going back safe:

- Within a train, a schema change may add tables and columns, never remove
  or retype them. An older image ignores what it does not know.
- `Schema.ailang` records a schema number. An image refuses to start
  PostgreSQL work on a database whose number belongs to a newer train, and
  says so on screen, instead of damaging it.

Changes that remove things wait for a new train. Before a train change, the
helper takes a `pg_dump` into `/data/system/`, and a PostgreSQL major
version upgrade runs `pg_upgrade` during the trial boot.

**Release-set apps.** Iceweasel, Mail Hound and MediaWerks follow the
running image. At every boot Init compares the installed versions with the
running image's manifest. If they differ, it installs the pinned kpac from
`/data/system/packages/` through the normal kpac transaction. Going back to
the previous image therefore also brings its apps back. Each package install
is already one database transaction.

**Apps the user installed from the store.** These keep updating from the
store on their own, as today. The train decides which catalog they come
from. A store package whose `requires kanso_base` the running train does
not meet stays at the version that works, and the App Store says why.

**User files and accounts.** These live in `/data` and PostgreSQL and are
never part of an update.

## Part 7: build outputs and the build cache

The owner asked whether an update system means keeping all the build
objects. There are two kinds, and they need different answers:

- **Release outputs** are the squashfs, kernel, initrd, microcode, kpacs and
  manifest of each published update. Keep these permanently on the depot
  server, with a copy in the GitHub release. Going back and deltas (below)
  both need the exact old files. That is about 700 MB per update.
- **Intermediate objects** are the buildroot output, Chromium's `out/`, and
  the Iceweasel objects. These only make the next build faster. Keep the
  latest set for each tree in the private `Kanso-Build-Cache` repository
  (already created; its files are on the Lexar stick and not uploaded yet).
  Older sets can be dropped.

Each manifest also records the commits of both repositories and the
toolchain, so a release can be rebuilt from source if ever needed.

**Smaller downloads later.** If the squashfs builds the same way every time
(`mksquashfs -reproducible`, fixed timestamps, sorted files), an update can
ship as a `zstd --patch-from` delta against the previous image, which is
often a small fraction of the full size. The delta is checked by the full
image's sha256 after it is applied, so it cannot produce a wrong image. This
is phase 5. Full images first.

## Part 8: security

- The manifest signature is checked before anything is downloaded, and every
  file is checked by sha256 before it is staged.
- The image is read-only while the machine runs. No app and no account can
  change a system file. Dev mode is the exception (below).
- Later, dm-verity can check every block of the image as it is read, with
  the root hash in the signed manifest. That catches a disk that changes the
  image after it was checked. It needs `CONFIG_DM_VERITY` and is phase 5.
- The private key stays where it is today. The owner signs every release.
  Agents build and test the unsigned outputs.
- Nothing from the build host (SSH keys, API logins) goes into a release
  image. `kanso-release.sh` already enforces this.

**Dev mode.** `kanso-dev on` already changes how home folders link. With
this design it also allows a writable layer over `/usr`, kept in
`/data/system/dev-overlay/`. The layer is thrown away at every update and
every commit, so a test file never outlives the version it was made for.
The QEMU dev image keeps its writable ext2 root and is not affected.

## Moving existing machines over

A machine on R4.x has the old layout: the system files are written straight
onto the big partition, with `/data` beside them. The first update of the
new kind:

1. Works like a normal update, and also copies the machine files from the
   table in Part 3 into `/data/etc`, and moves `/var` and `/root` into
   `/data`.
2. Writes the new GRUB core or EFI entries with the boot program.
3. After the first commit, moves the old system folders (`/usr`, `/bin`,
   `/lib`, ...) into `/data/system/old-root/`, and deletes them one update
   later.

If the trial fails, the old files are still in place and the old kernel
still boots them. Few machines exist yet, and a reinstall that keeps `/data`
is always an option.

## Phases

| Phase | What lands | How it is checked |
|---|---|---|
| 0 (with V5) | Fixed system uids and gids. `VERSION_ID` as the train, `KANSO_UPDATE`. Unsigned manifest written by `kanso-release.sh`. Release outputs kept per release | `kanso-release-check.py` fails on a moved uid. The manifest's hashes match `SHA256SUMS` |
| 1 | Manifest signing script (the owner runs it), verify code, publish to `depot/<train>/releases/`, "check for updates" in the App Store app (read only) | A test manifest with a bad signature, a wrong hash and a too-old `min-update` is refused in each case |
| 2 | Boot from an image file: installed boot program from `src/kanso/live/init.c`, `/data` layout, `/etc` binds, `/etc` writer sweep, installer writes the new layout | QEMU BIOS and UEFI: fresh install boots; all apps pass `kanso-app-sweep.sh`; nothing writes outside `/data` |
| 3 | Download, stage, arm, trial, commit, go back. GRUB script with the `test` module; `BootNext` for UEFI; Init health check; Updates page | QEMU: kill QEMU during each step and it still starts; a trial image whose Init fails makes the next start run the old one; going back works |
| 4 | Release-set apps follow the image; kpac cache; schema number and the "newer database" refusal; move-over update for R4.x machines | QEMU: go from update N to N+1 and back with user files, accounts and installed apps intact; an R4.1 guest moves over |
| 5 | Deltas, dm-verity, hardware profiles (Init sees repeated link errors on a port and suggests a `boot-args` entry) | Delta output matches the full image hash; a flipped byte in the image stops the boot with a message |

The PC goes last in every phase, after QEMU passes.

## Update audit, 2026-12-27

A sweep for things that work on a fresh install and break on an updated
machine. Fixed in the same change as this section:

- **System account numbers are pinned.**
  `config/buildroot/board/kanso/qemu-x86_64/system-users.txt` fixes
  `named` 100, `pipewire` 101, `postgres` 102 and `searxng` 103, the R4.1
  numbers, plus `lp` 104 (group `lp` 7) and group `lpadmin` 105 for the
  printing work (fbb64c40), whose CUPS accounts had moved pipewire,
  postgres and searxng up by one. `check-system-ids.sh` (post-fakeroot) stops the build when an
  account in 100-999 is missing from the table or has another number.
  Tested with Buildroot's `mkusers` and a new account that sorts first:
  nobody moved, and the check asked for the new line.
- **Service rows refresh on every boot.** 11 rows in
  `src/kanso/init/Schema.ailang` were `ON CONFLICT DO NOTHING`, so a change
  to a program path, environment, dependency or account reached fresh
  installs only. Every system service now updates every column but
  `enabled`. Six seeds held values that a later migration line corrected.
  They now hold the final values. Tested on PostgreSQL 16: an old machine's
  rows come out the same as a fresh install's, and `enabled = false` stays.
  `first_login` now waits for the registrar on fresh installs too. Before,
  its migration line ran before its row existed.

Found and left for later:

| Finding | Breaks when | Suggested fix |
|---|---|---|
| Init re-owns only the top of `/var/lib/pgsql`, not the files in it | a restore, or any uid change: PostgreSQL refuses to start and nobody can log in | When `PG_VERSION`'s owner is not `postgres`, re-own the tree before starting, and log it |
| `2026.4` is compiled into kpac (`kpac_create.cpp` requires exactly `>= 2026.4`; `pool.cpp` `is_base_provide` and `kpac_solv_ensure_base`; `plan.cpp` and `apply.cpp` fallbacks) | the first train change: `kpac create` refuses `>= 2027.1`, and the database base row keeps `2026.4` (`DO NOTHING`) | One version source: os-release and `/usr/share/kanso/base-provides`, as the live install path already reads. `ensure_base` updates the row |
| PostgreSQL major version is not checked against the data folder | an image with PostgreSQL 17 on a 16 cluster: no database, no login | Init compares `PG_VERSION` with the server's major and shows a message; `pg_upgrade` at a train change (Part 6) |
| `Library.PostgreSQL_Complete.ailang` has two different copies, `src/kanso/init/ailang-lib/` and `src/kanso/vfs/` | a fix lands in one copy | Done 2026-12-29: the vfs/ copy is deleted |
| `theme_values` and `themes` seeds are `DO NOTHING` | a release changes a default colour: updated machines keep the old one | Keep the user's own values apart from the defaults |
| A machine installed by copying the USB image keeps the image's fixed partition ids | a Kanso stick is plugged in at boot | Install with `kanso-install.sh` only. The update helper refuses to arm on the image ids |
| `run_init_tests.sh` phase A fails on committed main (`baduser was started`) | it fails before the schema steps run, so it checks nothing past phase A | Fix the test or the run_as check, separately |

## Open questions for the owner

1. **Train names.** `2027.1` with "update 3" shown to users (recommended),
   or names like "Kanso Sakura"?
2. **Signing key.** Sign releases with the existing package key
   (recommended for 2027.1, nothing new to keep safe), or a second key just
   for system releases?
3. **Layout.** Image files on the data disk (B, recommended) or two root
   partitions (A)?
4. **Downloads.** Download in the background and ask before restarting
   (recommended), or ask before downloading too?
5. **Images kept.** Current plus one previous (recommended, about 1.3 GB), or
   more?
6. **Store apps.** Should apps the user installed update on their own, or
   wait for the user in the Updates page (recommended for now)?
7. **Where big files live.** The kansoos.com depot as the main source, with
   GitHub releases as a copy (recommended)?
8. **Existing machines.** Move R4.x machines over with an update (more
   work), or reinstall them once and keep `/data` (recommended while there
   are only a few)?
