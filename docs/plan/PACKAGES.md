# PKG-002: Packages, the blob cache, and kanso-pack

This builds on PKG-001 (`PORTS_DESIGN.md`) and settles its first open
decision, activation. It keeps PKG-001's binding decisions: hpkg is
the format, apps link the kits statically, and apps `open()` real
files. It changes how an extracted package is stored. PKG-001 extracts
each package into its own prefix. This design stores every file once,
by content hash, in a cache on the root filesystem, and records the
package in the database.

## Principles

1. **The base image is the source of truth for the system.** Default
   apps, preferences, servers and the common libraries ship in the
   image. Packages are only what a user adds on top.
2. **The database is the record of what is installed.** The files on
   disk are a cache of it. A missing or damaged cache file is fetched
   again. It is never the reason an install is lost.
3. **One file, one copy.** Identical files from different packages are
   one blob.
4. **Nothing runs at install time.** A package carries files and
   declarations. It carries no scripts.
5. **The tool infers; the author confirms.** Everything that can be
   read from the built app is read from it.

## Two tiers

| Tier | What | Updated by | Atomicity |
|---|---|---|---|
| Base image | Kernel, glibc, Kanso kits, servers, default apps, common libraries | A whole new image | A/B root slots; boot switches slot; the old slot is the rollback |
| Packages | Apps and libraries a user installs | `pkgman` / KansoDepot | One database transaction |

The base image grows on purpose. It starts with the libraries the
image has today. A library moves into the base when three or more
packages would otherwise bundle it, or when an app in the base needs
it. Each library in the base is one less thing to upload, verify and
solve.

The image publishes what it provides in
`/usr/share/kanso/base-provides`: one line per soname and per Kanso
kit, with the image version at the top. kanso-pack and the solver
read it. A package built against image N installs on image N and on
any later image that still lists the same sonames.

## The package file

hpkg v2, zstd, as PKG-001 decided. Kanso uses a small part of it.

Kept:

- The container: header, heap, TOC, package attributes.
- Files, directories and symlinks, with mode and xattrs. App resources
  are already in the ELF (`.kanso.rsrc`); the xattrs are the MIME type
  and app signature attributes Tracker reads.
- Package attributes: name, version, summary, description, vendor,
  architecture, `requires`, `provides`, and the checksum.

Cut. The Kanso writer refuses these, and the Kanso reader ignores
them:

- `global-writable-files`, `user-settings-files`, and the
  settings-merge rules. Settings belong to the app and live in the VFS
  settings tables.
- Post-install and pre-uninstall scripts.
- `replaces`, `conflicts`, `freshens`, and package groups.
- The `.self` / `_haiku` system-package conventions.

Added, as package attributes:

- `kanso:service` rows, declared as data (name, binary, `run_as`,
  dependencies) and inserted into `services` by the installer. This
  replaces what install scripts did.
- `kanso:category` for the Deskbar menu.
- `kanso:signature`, reserved for the per-package signature
  (Signing below).

## The store

### Blob cache

```
/var/kanso/blobs/ab/abcdef…   one file per blob, root:root, read-only
```

The key is sha256 over the content and the sorted xattr set. Two files
with the same bytes but different MIME attributes are two blobs,
because a hard link shares one inode and therefore one set of xattrs.

### Activation by hard link

A package's files appear at their paths as hard links to blobs:

```
/usr/lib/kanso/package-links/<name>/bin/App   -> same inode as /var/kanso/blobs/…
/usr/bin/App                                  -> hard link, for PATH
/usr/share/kanso/apps/App                     -> hard link, for the Deskbar menu
```

Hard links, not symlinks. An app that finds its own directory through
`/proc/self/exe` sees its package path, not the blob path, so files
installed next to the binary are found. Both directories are on the
root filesystem, which hard links require. Home-location packages use
`/var/kanso/home/<uid>/package-links/<name>/` on the same filesystem,
owned by that uid. Their Deskbar entry is a symlink in that account's
`B_USER_DESKBAR_DIRECTORY`, so the app appears only in that account's
Applications menu.

### Tables

The `packages`, `package_files` and `applets` tables in
`vfs/Schema.ailang` grow. They are not replaced.

| Table | Columns added |
|---|---|
| `packages` | `location` (`system` / `home`), `owner_uid`, `state` (`active`, `previous`, `failed`), `previous_version`, `source`, `signer`, `installed_at` |
| `package_files` | `path`, `blob`, `mode`, `kind` (`file`, `dir`, `symlink`, `link-target`) |
| `blobs` (new) | `sha256` primary key, `size`, `verified_at` |
| `package_requires` (new) | `package`, `needs` (a soname, a kit, or a package name), `kind` |

A blob's reference count is a query over `package_files`. It is not a
stored column.

### Install

1. Verify the package checksum, and the signature once signing is on.
2. Solve. Pull in any package dependencies.
3. Write each file to the cache as `blobs/xx/<hash>.new`, check the
   hash, then rename it. A blob that already exists is skipped.
4. In one transaction: insert or update `packages`, `package_files`,
   `package_requires`, `applets` and `services`. The old version's
   rows stay, with `state = previous`.
5. Create the hard links for the new version, then remove the links
   that only the old version had.

When step 5 fails, the transaction's `previous` rows rebuild the old
links. A crash between steps 4 and 5 is repaired at the next boot:
Init compares `package_files` against the links on disk and fixes the
links.

### Uninstall, rollback, cleanup

- **Uninstall:** delete the package's rows and links in one pass.
- **Rollback:** swap `state` between `active` and `previous`, then
  relink. The blobs are still in the cache.
- **Cleanup:** deferred. Unreferenced blobs stay in the cache. A later
  pass asks the user before deleting them, either on request or when
  the disk runs low.
- **Repair:** `pkgman verify` rehashes the blobs and fetches the bad
  ones again from the package's source.

## Dependencies

kanso-pack reads each ELF's `DT_NEEDED` and checks each soname against
`base-provides`:

- **In the base:** nothing to record.
- **Provided by a known Kanso package:** recorded as a package
  requirement.
- **Neither:** kanso-pack stops and names the library. The author
  bundles it in the package or depends on a package that provides it.

libsolv (already in Buildroot, and the solver Kanso's package kit
uses) solves package against package. The base image is one fixed
input to the solver, not a set of solvable packages, so the solver
never proposes changing the base.

## kanso-pack

One command, plus a window in front of it.

```
kanso-pack <build-dir-or-binary> [--out dir] [--key key]
```

It reads:

- the app signature, version and MIME types from `.kanso.rsrc`;
- the sonames and Kanso kits from `DT_NEEDED`;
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

It writes one `.hpkg`, signed when a key is given, and a report: the
files, the requirements, and anything bundled.

The GUI is the same steps as a form: drop a built app on the window,
check the inferred fields, fill in the three it asks for, press Build.

## Signing

Signing comes after install, uninstall and rollback work unsigned.

- The repository index (`hpkr`) is signed with minisign. That is
  already Kanso's convention (`repo.minisig`).
- Each package's sha256 is in the signed index.
- A per-package signature goes in `kanso:signature`, so a package
  installed from a file (not from a repository) is verified too.
- Trusted keys ship in the base image under
  `/usr/share/kanso/keys/`. Adding a key is an administrator action
  that shows the key's name and fingerprint.
- Unsigned packages install only with developer mode on. Only an
  administrator turns it on, either for the whole machine or for
  named accounts.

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

KansoDepot becomes a front end for the catalog. Installed apps come
from `packages`. Available apps come from the configured repositories'
indexes. Install, remove and roll back call the same code `pkgman`
uses. It has no package daemon and no packagefs. The HaikuDepot server
protocol (ratings, screenshots, the web service) is removed. A Kanso
repository index carries the summary, icon and screenshots it
displays.

KansoDepot stays out of the build until phase 2 lands.

## Phases

| Phase | Delivers | Done when |
|---|---|---|
| 1. Reader | hpkg read path ported (from the 25k-line package kit: the reader, the heap and TOC, attributes); writer refuses the cut features | Every package in a test set lists and extracts byte-identically to upstream `package extract` |
| 2. Store | Blob cache, tables, install / uninstall / rollback, boot-time link repair | Install, upgrade, rollback, uninstall of 3 test apps; crash injected between steps 4 and 5 recovers on boot |
| 3. kanso-pack CLI | Inference, `base-provides`, `kanso-pack.toml`, report | 10 default apps packed with no hand-written metadata beyond summary and category |
| 4. pkgman + repositories | Index read, libsolv, `kanso-repo add` | Install from a local repository with a two-level dependency |
| 5. KansoDepot | Catalog UI rewired | Browse, install, remove, roll back from the window |
| 6. Signing | minisign index, per-package signature, key store, developer mode | Tampered package and tampered index both refused with a clear message |
| 7. kanso-pack GUI, SDK | The window, the SDK package | An app built outside the Kanso tree installs on a test image |

Phases 1 and 2 are the dependency of everything else. Phase 3 can
start with phase 2.

## Decisions

Settled:

- **Base image library list:** what the image has today; grow by the
  three-package rule.
- **Blob cleanup:** deferred. When it is built, it asks the user, on
  request or when the disk runs low.
- **Developer mode:** administrator-only, for the whole machine or per
  account.
- **Install location:** Haiku's two locations stay.
  - **System:** an administrator installs; every account sees the app.
    GUI apps go to `/usr/share/kanso/apps` (`B_SYSTEM_APPS_DIRECTORY`)
    and the Deskbar Applications menu; command-line tools go to
    `/usr/bin`.
  - **Home ("just for me"):** any account installs for itself, with no
    administrator. Only that account sees the app. Unsigned packages
    still need developer mode for that account.
