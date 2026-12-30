# PKG-002: Packages, the blob cache, and kanso-pack

The shipping container for first-class native apps is KPac, specified in `docs/plan/KPAC.md`. The hpkg format and the `/var/kanso/packages` layout in this document are historical.

This builds on PKG-001 (`PORTS_DESIGN.md`) and settles its first open
decision, activation. It keeps PKG-001's binding decisions: hpkg is
the format, apps link the kits statically, and apps `open()` real
files. It changes how an extracted package is stored. PKG-001 extracts
each package into its own prefix. This design stores every file once,
by content hash, in a cache on the persistent filesystem. It activates
each version as an immutable directory and records the package in the
database.

It also takes the binding decisions of the G40 lane
(`lanes/G40-PKG-solver-vfs.md`, 2026-12-10); "Relation to G40" below
lists where the two meet.

## Principles

1. **The base image is the source of truth for the system.** Default
   apps, preferences, servers and the common libraries ship in the
   image. Packages are only what a user adds on top.
2. **The database is the record of what is installed.** The files on
   disk are a cache of it. A missing or damaged cache file is fetched
   again. It is never the reason an install is lost.
3. **One file, one copy.** Identical files from different packages are
   one blob, provided their mode and xattrs also match.
4. **Nothing runs at install time.** A package carries files and
   declarations. It carries no scripts.
5. **A version never changes once activated.** Upgrade stages a new
   version beside the old one and switches one symlink.
6. **Declarations grant nothing.** A signature proves who built a
   package. What it may do is decided by where it is installed and by
   who approved it.
7. **The tool infers; the author confirms.** Everything that can be
   read from the built app is read from it.

## Two tiers

| Tier | What | Updated by | Atomicity |
|---|---|---|---|
| Base image | Kernel, glibc, Kanso kits, servers, default apps, common libraries | A whole new image | A/B root slots; boot switches slot; the old slot is the rollback |
| Packages | Apps and libraries a user installs | `pkgman` / KansoDepot | One database transaction, then one `rename()` of a symlink |

The base image grows on purpose. It starts with the libraries the
image has today. A library moves into the base when three or more
packages would otherwise bundle it, or when an app in the base needs
it, and only if its ABI is stable and the cost of maintaining it in
the image is acceptable. A library that breaks ABI on minor releases
stays bundled.

The image publishes what it provides in
`/usr/share/kanso/base-provides`. The first line is the image version,
which is the release of the virtual package `kanso_base` (G40). A
package built for release R requires `kanso_base >= R`.
After that comes one line per Kanso kit and one line per soname,
followed by the symbol versions that library defines
(`.gnu.version_d`), for example `libc.so.6 GLIBC_2.2.5 … GLIBC_2.38`.
kanso-pack, the solver and the image updater read it.

### Where packages live

Packages must survive an image change, and hard links cannot cross
filesystems. So everything a package owns lives on one persistent
filesystem, outside the root slots:

```
/var/kanso/packages/
    blobs/ab/abcdef…              the blob cache
    system/<name>/<version>/      system packages, one directory per version
    system/<name>/current         -> <version>
    home/<uid>/<name>/<version>/  home packages
    home/<uid>/<name>/current     -> <version>
    bin/                          entry symlinks for PATH
    apps/                         entry symlinks for the Deskbar menu
```

Today the root filesystem is one ext4 partition, and `/var` is on it.
When the A/B layout lands, `/var/kanso` (with `/home`) moves to the
persistent data partition, and both slots mount it at the same path.
Nothing package-related is written under `/usr`. The image provides
only fixed pointers into this tree: `/var/kanso/packages/bin` on the
default `PATH`, `/var/kanso/packages/apps` as a second directory in
Deskbar's Applications scan, and `find_directory` returning
`system/` for `B_PACKAGE_LINKS_DIRECTORY`.

At startup, the installer checks that `blobs/` and every activation
directory have the same `st_dev`. If they differ, it refuses to
install and reports why.

## The package file

hpkg v2, zstd, as PKG-001 decided. Kanso uses a small part of it.

Kept:

- The container: header, heap, TOC, package attributes.
- Files, directories and symlinks, with mode and xattrs. App resources
  are already in the ELF (`.kanso.rsrc`); the xattrs are the MIME type
  and app signature attributes Tracker reads.
- Package attributes: name, version, summary, description, vendor,
  architecture, `provides`, `requires`, `conflicts`, `replaces`,
  `supplements` (binding in G40), and the checksum.

Cut. The Kanso writer refuses these, and the Kanso reader ignores
them:

- `global-writable-files`, `user-settings-files`, and the
  settings-merge rules. Settings belong to the app and live in the VFS
  settings tables.
- Post-install and pre-uninstall scripts.
- `freshens` and package groups.
- The `.self` / `_haiku` system-package conventions.

Added, as package attributes:

- `kanso:service` rows, declared as data (name, binary, `run_as`,
  dependencies). After the checks in Services, the installer inserts
  them into `services`. This replaces what install scripts did.
- `kanso:category` for the Deskbar menu.
- `kanso:signature`, the per-package signature over the manifest
  (Signing below).

### What a package may contain

Both kanso-pack and the installer refuse a package that breaks any of
these rules. Neither drops the offending entry and continues.

- Every path is relative, normalized, free of NUL bytes, and contains
  no `.` or `..` component.
- A symlink's target, resolved inside the version directory, stays
  inside it.
- Entries are regular files, directories and symlinks only. No device
  nodes, FIFOs or sockets.
- No setuid, setgid or sticky bits.
- Xattr names are in the `user.kanso.` namespace only.

## The store

### Blob identity

A blob is a regular file. Its key is

```
H = sha256(serialize(content, mode, xattrs))
```

with one unambiguous serialization:

```
"kanso-blob-v1\0"
u64le content length, content bytes
u32le mode
u32le xattr count
per xattr, sorted by name bytes:
    u32le name length, name bytes, u32le value length, value bytes
```

`mode` is normalized before hashing to exactly `0444` or `0555`. It is
`0555` when the package gave the file any execute bit. Every blob is
`root:root`. Two files with the same bytes but a different MIME
attribute, or a different execute bit, are two blobs, because a hard
link shares one inode, and so one mode and one set of xattrs.

Blobs are immutable to everyone but root, and that covers blobs that a
home install brought in. No user owns a blob inode, and no blob has a
write bit, so no user can change a file that other packages share. The
installer never opens a blob for writing after its rename into the
cache. It does not use `chattr +i`, because the kernel refuses new
hard links to an immutable inode.

Package rows hold H only, never a path. One function turns H into the
blob's path, so Phase 3 can move the blobs into the encrypted store
without touching a package row, as G40 requires.

`blobs` and every version directory are created by the installer
(Init, as root), never by the user. That also matches
`fs.protected_hardlinks`.

### Activation: versioned directories

Each version of a package is a directory of hard links to blobs:

```
system/Foo/1.0/bin/Foo        hard link to blobs/…
system/Foo/1.1/bin/Foo        hard link to blobs/… (a different blob, or the same one)
system/Foo/current            -> 1.1
bin/Foo                       -> ../system/Foo/current/bin/Foo
apps/Foo                      -> ../system/Foo/current/bin/Foo
```

The hard link inside the version directory is the one canonical
location of each file. `/proc/self/exe` reports the path that was
executed, and a hard link is a path in its own right. So entry points
are symlinks, not more hard links. The kernel resolves a symlink
before exec, so `/proc/self/exe` is always
`system/Foo/1.1/bin/Foo`, through `current`. An app that finds its
resources next to its binary finds the right ones.

A running process is pinned to the version directory it started
from. An upgrade switches `current` to 1.2, but the process keeps
reading 1.1's files until it exits. No process ever sees a mix of two
versions.

Directory ownership:

- `system/…`: `root:root`, `0755`.
- `home/<uid>/…`: `root:<uid>`, `0750`. Only that account (and root)
  can read it, and only root can change it. That account's Deskbar
  entry is a symlink in its `B_USER_DESKBAR_DIRECTORY`, so the app
  appears only in that account's Applications menu. Its command-line
  entries go in `~/.local/bin`.

### Tables

The `packages`, `package_files` and `applets` tables in
`vfs/Schema.ailang` grow. They are not replaced.

| Table | Columns added |
|---|---|
| `packages` | one row per installed version: `location` (`system` / `home`), `owner_uid`, `state` (`staged`, `active`, `previous`, `failed`), `source`, `signer`, `manifest_sha256`, `installed_at` |
| `package_files` | `path`, `kind` (`file`, `dir`, `symlink`, `entry`), `blob` (files), `target` (symlinks and entries), `mode` (dirs) |
| `blobs` (new) | `hash` (H) primary key, `size`, `mode`, `verified_at` |
| `package_resolvables` (new, from G40) | `package_name`, `scope`, `kind` (`provides`, `requires`, `conflicts`, `replaces`, `supplements`, `base`), `name` (a package, soname or kit), `op`, `version`, `compat_version`, `symbol_version` (nullable, `base` rows) |
| `services` | `package`, `location`, `owner_uid` |

A blob's reference count is a query over `package_files` for every
version whose state is `staged`, `active` or `previous`. It is not a
stored column.

### Install

1. Verify the transport checksum against the index, when the package
   came from a repository.
2. Check what the package may contain (above), and check its
   declarations (Services below).
3. Solve. Pull in any package dependencies. Check the base
   requirements against `base-provides`.
4. Write each file to the cache as `blobs/xx/<H>.new`, computing H as
   it writes. A blob that already exists is skipped.
5. Build the manifest from the computed hashes and verify the
   signature (Signing below). On failure, delete the `.new` files and
   stop. On success, rename each `.new` into place.
6. Build the version directory as `Foo/1.1.staging/`, then rename it
   to `Foo/1.1/`.
7. In one transaction: insert the 1.1 rows (`packages`,
   `package_files`, `package_resolvables`, `applets`, `services`) as
   `active`, and set 1.0 to `previous`.
8. Point `current` at 1.1: create `current.new -> 1.1`, then
   `rename()` it over `current`. That rename is the atomic switch.
9. Create entry symlinks that 1.1 adds. Remove entry symlinks that only
   1.0 had. Entries that both versions share already point through
   `current` and do not change.
10. ServiceDaemon reloads the package's services.

Crash recovery at boot, run by Init before ServiceDaemon starts:

- A `*.staging` directory, or a version directory that no row names,
  is deleted. The crash came before step 7.
- If the database names 1.1 `active` but `current` points at 1.0, the
  crash came between steps 7 and 8. `current` is switched to 1.1.
- Entry symlinks are compared against `package_files` and fixed.
- Leftover `.new` blobs are deleted.

### Uninstall, rollback, cleanup

- **Uninstall:** stop the package's services, then delete its rows in
  one transaction, services included. Then remove its entry symlinks,
  `current`, and its version directories.
- **Rollback:** in one transaction, swap `active` and `previous`. Then
  switch `current` back with the same `rename()`, and fix the entry
  symlinks. Nothing is fetched. The old version directory is still on
  disk.
- **Retention:** each package keeps its `active` and `previous`
  version directories. An older directory is deleted after the next
  successful upgrade. If a running process's `/proc/<pid>/exe` is still
  inside it, deletion waits until the next boot.
- **Cleanup:** unreferenced blobs stay in the cache until the user asks
  for a cleanup or the disk runs low, and even then the user is asked
  first. A blob referenced by a `previous` version is referenced: a
  rollback never has to fetch.
- **Repair:** `pkgman verify` rehashes the blobs and fetches the bad
  ones again from the package's source.

## Dependencies

kanso-pack reads each ELF's `DT_NEEDED`, plus the symbol versions it
needs (`.gnu.version_r`), and checks each soname against
`base-provides`:

- **In the base:** recorded as a `base` requirement, with each symbol
  version the binary needs (for example `libc.so.6 GLIBC_2.34`).
  Being satisfied today does not mean the requirement is dropped.
- **Provided by a known Kanso package:** recorded as a `package`
  requirement.
- **Neither:** kanso-pack stops and names the library. The author
  bundles it in the package or depends on a package that provides it.

A soname match alone does not prove ABI compatibility. Where a library
versions its symbols, the version is the check. Where it does not, the
match is soname only, and kanso-pack's report says so. That is one of
the costs the base promotion rule weighs.

libsolv (already in Buildroot, and the solver Kanso's package kit
uses) solves package against package. The base image is one fixed
input to the solver, not a set of solvable packages, so the solver
never proposes changing the base. `base` requirements are checked, not
solved.

**The image updater asks the database first.** Before it makes a new
slot the boot default, it compares every `base` row of every
`active` package against the new image's `base-provides`. Any
requirement the new image does not meet is listed, with the packages
that need it, before the switch. The user can wait for updates to
those packages or switch anyway, knowing which apps will not start.

## Services

A `kanso:service` declaration is a request. The installer enforces
these rules:

- **Home packages** register services only under their owner's uid. A
  `run_as` other than the owner refuses the whole install.
- **System packages** register services only with administrator
  approval. The approval screen lists each service and its `run_as`.
  A root service is named as one.
- **A signature is not a privilege.** A trusted key proves who built
  the package. It does not approve its services.
- **`binary` is a path inside the package**, resolved through its
  `current` directory. A service cannot run a file another package
  owns, and it cannot run a base file.
- **Uninstall removes the registrations.** The service rows are
  deleted in the same transaction as the package rows, after the
  services are stopped.

## kanso-pack

One command, plus a window in front of it.

```
kanso-pack <build-dir-or-binary> [--out dir] [--key key]
```

It reads:

- the app signature, version and MIME types from `.kanso.rsrc`;
- the sonames, symbol versions and Kanso kits from the ELF;
- the files to ship: the binary, plus a `data/` folder next to it when
  one exists.

It asks only for what it cannot read: the summary, the description,
and the Deskbar category. The answers are saved in `kanso-pack.toml`
next to the build, so the next build asks nothing:

```toml
summary = "Pixel editor"
category = "Graphics"
# Optional. Only when inference is wrong.
extra-files = ["help/"]
```

It checks the contents rules, then writes one `.hpkg`, signed when a
key is given, and a report: the files, the requirements, anything
bundled, and any base library matched by soname only.

The GUI is the same steps as a form: drop a built app on the window,
check the inferred fields, fill in the three it asks for, press Build.

## Signing

Signing comes after install, uninstall and rollback work unsigned.

### What is signed

A signature inside the file cannot cover the file. So it covers a
canonical manifest instead, which is rebuilt from the package's
contents, not read from its bytes:

```
"kanso-pkg-manifest-v1\n"
name, version, architecture
every package attribute except kanso:signature, sorted by name
every entry, sorted by path bytes:
    path, kind, then H (file), target (symlink), or mode (dir)
```

Each field is length-prefixed in the same form as the blob
serialization. `kanso:signature` holds a minisign signature over these
bytes. Since H covers content, mode and xattrs, the signature covers
all three. It does not depend on compression or heap layout, so
recompressing a package does not invalidate it. `manifest_sha256` on
the `packages` row records what was verified.

### Keys and policy

- The repository index (`hpkr`) is signed with minisign. That is
  already Kanso's convention (`repo.minisig`). For each package, the
  index lists the sha256 of the whole file, used as a transport check,
  and the manifest sha256.
- A package installed from a file (not from a repository) is verified
  by its `kanso:signature`.
- Trusted keys ship in the base image under
  `/usr/share/kanso/keys/`. Adding a key is an administrator action
  that shows the key's name and fingerprint.
- Unsigned packages install only for an account that has developer
  mode on. Developer mode is per account, and only an administrator
  turns it on. An administrator can also turn it on for the whole
  machine.

## Third-party path

Third parties use the same tools Kanso uses. No separate toolchain.

1. **SDK.** The `kanso-sdk` Buildroot package: the cross toolchain,
   the sysroot, Kanso headers, and `base-provides` for one image
   version.
2. **Build.** CMake with `cmake/KansoApps.cmake`, which is what the
   default apps use.
3. **Pack.** `kanso-pack` with the developer's own key.
4. **Publish.** A repository is a directory: the `hpkr` index, its
   `.minisig`, and the packages. `kanso-repo add <dir>` regenerates
   and signs the index. Any web server can serve it.
5. **Install.** The user adds the repository's URL and key once in
   KansoDepot, or opens a `.hpkg` file directly.

## KansoDepot

KansoDepot was deleted from the tree on 2026-12-29. The App Store window
is `src/kanso/apps/depot` (Depot). The plan below is history.

KansoDepot becomes a front end for the catalog. Installed apps come
from `packages`. Available apps come from the configured repositories'
indexes. Install, remove and roll back call the same code `pkgman`
uses. It has no package daemon and no packagefs. The HaikuDepot server
protocol (ratings, screenshots, the web service) is removed. A Kanso
repository index carries the summary, icon and screenshots it
displays.

KansoDepot stays out of the build until phase 2 lands.

## Relation to G40

G40 (lane PKGSOLVE) is the solver, install-scope and trust lane. Its
binding decisions stand: hpkg with provides / requires / conflicts /
replaces / supplements; installed state only in the database;
`kanso_base` per release; "for me" or "for everyone", with
administrator elevation offered to every account; libsolv fed from the
database. This document adds the store (blob cache, versioned
directories, the install transaction) and kanso-pack, and uses G40's
`package_resolvables` table, with a `symbol_version` column for base
requirements.

One rule changed after G40: G40 allows unsigned packages with a
warning; on 2026-12-12 the user decided unsigned packages need
developer mode, which an administrator turns on (Signing above).

## Phases

| Phase | Delivers | Done when |
|---|---|---|
| 1. Reader | hpkg read path ported (from the 25k-line package kit: the reader, the heap and TOC, attributes); writer refuses the cut features | Every package in a test set lists and extracts byte-identically to upstream `package extract` |
| 2. Store | Blob identity, blob cache, versioned directories, tables, system and home locations, install / uninstall / rollback, contents and service checks, boot repair, same-filesystem check | Install, upgrade, rollback and uninstall of 3 test apps in both locations. A crash injected after steps 6, 7 and 8 recovers on boot. An app running across an upgrade keeps its old resources. A home package that declares a root service is refused. Two packages with identical bytes but a different execute bit get two blobs |
| 3. kanso-pack CLI | Inference, symbol versions, `base-provides` with version definitions, `kanso-pack.toml`, report | 10 default apps packed with no hand-written metadata beyond summary and category |
| 4. pkgman + repositories | Index read, libsolv, `kanso-repo add`, the base-compatibility query | Install from a local repository with a two-level dependency. A test image missing a required `GLIBC_` version names the affected package before a slot switch |
| 5. KansoDepot | Catalog UI rewired | Browse, install, remove, roll back from the window |
| 6. Signing | Manifest, minisign index, per-package signature, key store, developer mode | A tampered package, a tampered index, and a recompressed package are handled correctly: the first two refused with a clear message, the third accepted |
| 7. kanso-pack GUI, SDK | The window, the SDK package | An app built outside the Kanso tree installs on a test image |

Phases 1 and 2 are the dependency of everything else. Phase 3 can
start with phase 2.

## Decisions

Settled:

- **Home packages:** built now, in phase 2. Multi-user already works.
  - **System:** an administrator installs; every account sees the app.
    Entries go in `/var/kanso/packages/apps` (Deskbar) and
    `/var/kanso/packages/bin` (`PATH`).
  - **Home ("just for me"):** any account installs for itself, with no
    administrator. Only that account sees the app. Its blobs are still
    root-owned and shared. Unsigned packages still need developer mode
    for that account.
- **Base image library list:** what the image has today; grow by the
  three-package rule, subject to ABI stability and maintenance cost.
- **Unused blobs:** retained until the user asks for a cleanup or the
  disk runs low. A blob referenced by a rollback version is never
  collected.
- **Developer mode:** per account by default, and controlled by an
  administrator. An optional setting turns it on for the whole
  machine.
- **Store location:** one persistent filesystem under
  `/var/kanso/packages`, outside the root slots. Blobs and activation
  directories are always on the same filesystem.
