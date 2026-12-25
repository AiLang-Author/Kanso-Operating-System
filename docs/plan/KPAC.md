# KPac: on-disk package container, CMake pack step, and VFS activation

| | |
|---|---|
| Author | Ailang-author |
| Date | 2026-12-14 |
| Signature requirement | 2026-12-15, revised 2026-12-16, Key Decision 11 |
| Store-package launch | 2026-12-16, `docs/plan/KPAC_LAUNCH.md` |
| Status | Draft |
| Tree | `/home/bob/kanso-wt/main` (branch `main`) |
| Supersedes as a shipping format | Haiku hpkg, the PKG-002 layout in `docs/plan/PACKAGES.md`, and the hpkg recommendation in `docs/plan/PORTS_DESIGN.md` and `docs/plan/lanes/G40-PKG-solver-vfs.md` |

This document is the v1 specification. The byte layout, checksum coverage, zstd rule, exit codes, CMake arguments, extract behavior, and stage walk below are frozen. An implementer does not invent a field or a rule for any of those. It is not an implementation.

The OS working tree is dirty (print kit, OpenGL, netservices2). Those edits are unrelated. They are not shipped behavior and this plan does not touch them. `src/haiku-upstream` is a submodule and is not edited. `scripts/kanso-install.sh` is the disk installer and is not the package tool.

## Overview

First-class native apps — the programs the OS tree builds with `kanso_port_program` — will ship in a new container named **KPac** (extension `.kpac`). Haiku hpkg does not suit Kanso: the container exists to feed packagefs, it carries users, groups, global-writable directories and post-install scripts, and its metadata is a `.PackageInfo` document that only the Haiku package kit can parse. That kit is not in the Kanso build. KansoDepot includes the Haiku reader and is held out of the tier-1 list because of it.

KPac is a little-endian userspace file. Version 1 has a 176-byte header and an identity section (name, version, architecture, summary) immediately after it. A compiled library (`libkpac`) writes and reads it. A CLI (`kpac`) is a thin front end over that library. CMake configures, builds, and `install()`s into a stage directory, then invokes `kpac create`. The installed machine does not run CMake. Install reads the KPac, stores member bytes as VFS blobs under `/data/blobs/{uuid}.blob`, writes manifest and applet rows, and publishes names. The archive bytes themselves are not a VFS node. Payload bytes are not a second tree under `/usr`.

v1 does not solve dependencies and does not install into a home directory. `kpac verify` and library activation warn on a missing signature and still succeed. The helper requires a signature that verifies. A missing `/usr/share/kanso/keys/kanso-packages-2026.pub` is the same refusal as a bad key file. That rule is Key Decision 11. v1 does record `PROVIDES` and `REQUIRES` so a later libsolv pool can be built without Haiku's `repo_haiku.h`. Launching an installed store package is `docs/plan/KPAC_LAUNCH.md`.

## Background and motivation

### What the tree does today

`kanso_port_program` (`cmake/KansoApps.cmake`, lines 12–113) builds three artifacts: a static archive `kanso_port_<target>` for the link probe, a shared module `<Name>.so` under `lib/kanso/apps` (what `load_add_on` maps; a PIE executable cannot be dlopened), and a thin executable `kanso_bin_<target>` whose `OUTPUT_NAME` is `<Name>`. The stub (`cmake/KansoApps.cmake` lines 94–103) calls `kanso_app_main`. `kanso_finish_ported_apps` (same file, lines 204–275) links the module to `kanso_be` (`libbe.so`) and `kanso` (`libkanso.so`), and links the executable to the module path with `-Wl,--no-as-needed`.

Resources from `*.rdef` are attached to the executable, not the module. `kanso_add_resources` (`cmake/KansoResources.cmake` lines 81–88) runs `objcopy --add-section .kanso.rsrc=<rsrc> --set-section-flags .kanso.rsrc=readonly,noload`. The section payload is the file `${CMAKE_BINARY_DIR}/rsrc/<target>.rsrc` (line 57). At pack time the signature and the icon live in that file. They are not Linux xattrs. `scripts/kanso-bootattrs.sh` later runs `mimeset` on the image, which is a different step and is not the pack step.

The root `CMakeLists.txt` lists tier-1 apps at lines 123–129. StyledEdit is in that list. Its directory calls:

```cmake
kanso_port_program(StyledEdit
    LIBS kanso_tracker_so kanso_translation_so
)
```

(`src/kanso/apps/stylededit/CMakeLists.txt`). `StyledEdit.rdef` records version 1.0.0 and signature `application/x-vnd.Kanso-StyledEdit`. KansoDepot is intentionally absent: `CMakeLists.txt` lines 136–137 say it waits for `BPackageReader`, which is not ported. Its sources include `<package/hpkg/PackageReader.h>` (`OpenPackageProcess.cpp`, `PackageManager.cpp`, `PackageContentsView.cpp`).

`find_directory` is implemented in `src/kanso/libs/libkanso/image/paths.cpp`. `kArch` is `x86_64` (line 36). `kSysLog` is `/var/log/kanso` (line 42). `B_PACKAGE_LINKS_DIRECTORY == 4003` is asserted at line 68. As of this reading:

| which | path | lines |
|---|---|---|
| `B_SYSTEM_BOOT_DIRECTORY` | `/usr/lib/kanso/boot` | 309–311 |
| `B_SYSTEM_BIN_DIRECTORY` | `/usr/lib/kanso/bin` | 314–316 |
| `B_SYSTEM_NONPACKAGED_BIN_DIRECTORY` | `/usr/lib/kanso/non-packaged/bin` | 330–331 |
| `B_PACKAGE_LINKS_DIRECTORY` | `/usr/lib/kanso/package-links` | 335–337 |
| `B_APPS_DIRECTORY`, `B_SYSTEM_APPS_DIRECTORY`, `B_UTILITIES_DIRECTORY` | `/usr/share/kanso/apps` | 353–357 |
| `B_SYSTEM_HEADERS_DIRECTORY` | `/usr/share/kanso/develop/headers` | 366–368 |
| `B_SYSTEM_DESKBAR_DIRECTORY` | `/usr/share/kanso/deskbar/menu` | 369–370 |
| `B_SYSTEM_PACKAGES_DIRECTORY` | `/usr/share/kanso/packages` | 371–373 |

`/usr/bin` is not a `find_directory` return. The image and Deskbar already launch there. `scripts/kanso-deskbar-links.sh` line 70 writes `/usr/bin/<binary>`. The relative symlink `../../../bin/StyledEdit` from `usr/share/kanso/apps` resolves to `usr/bin/StyledEdit`. KPac executable members use `/usr/bin/<OUTPUT_NAME>`. They are not moved to `usr/lib/kanso/bin`.

`docs/plan/PACKAGES.md` (PKG-002) describes a different tree, `/var/kanso/packages/<system|home/uid>/<name>/<version>/`, and says `find_directory(B_PACKAGE_LINKS_DIRECTORY)` should return `/var/kanso/packages/system`. That note was never applied to `paths.cpp`. This spec does not apply it either. `paths.cpp` stays as it is.

Deskbar's image menu is not a scan of those directories at runtime. `scripts/kanso-deskbar-links.sh` reads `src/kanso/data/deskbar/categories` and writes `/usr/share/kanso/deskbar/applications.tab`. The awk at lines 45–54 splits each categories line on whitespace into `$1` category, `$2` binary, `$3` menu name (one field; empty means the binary name). A menu name with a space is cut. The script then hard-codes the menu directory names (`Applications`, `Desktop applets`, `Preferences`, `Demos`) and writes a tab-separated row (line 70):

```
<section> \t <menu name> \t /usr/bin/<binary>
```

`AppList.ailang` splits that file on tabs. A fourth tab is not a column. The scanner (`AppList_Load`, lines 159–168) writes a NUL over every tab, including a fourth one, so the extra field becomes a NUL inside field 3 and truncates the path. KPac does not add a fourth field to `applications.tab` and does not depend on one.

`AppList_Load` deletes `origin = 'system'` (line 138) and then inserts every tab row through `AppList_Insert` (line 111):

```sql
INSERT INTO applications (section, name, path, signature, icon, origin)
VALUES ($1, $2, $3, $4, $5, 'system')
ON CONFLICT (section, name) DO UPDATE
SET path = $3, signature = $4, icon = $5, origin = 'system'
```

Line 138 is not sufficient to preserve a package row. A package row whose `(section, name)` is also in `applications.tab` survives the `DELETE` and is then overwritten back to `origin = 'system'`, with the tab's path, signature, and icon. A name that appears in the tab is owned by Init on every boot. A package may insert an `applications` row only when that `(section, name)` is absent from the tab. StyledEdit is in the categories file, so its system row is left alone. `origin = 'system'` is reserved for Init. A package name of `system` is rejected so a package cannot occupy that origin.

The VFS catalog is PostgreSQL, bootstrapped by `VFS_Schema_Bootstrap`. `src/kanso/init/VFS_Schema.ailang` is a symlink to `src/kanso/vfs/Schema.ailang`. `src/kanso/init/OS/FileTree.ailang` is a symlink to `src/kanso/vfs/FileTree.ailang`. The same is true of `OS/FileTreeEdit.ailang` and `OS/UUIDStore.ailang`. Edit the vfs target once. Init calls `Schema_Bootstrap`, `VFS_Schema_Bootstrap`, and `VFS_Schema_SeedData` on every schema open (`Init.ailang` lines 1995–1997), then `AppList_Load` (line 1998). The live columns are:

- `packages` (`Schema.ailang` lines 201–240): `name` primary key, plus `display_name`, `version` default `'1.0'`, `binary_path`, `has_binary`, `installed`, `installed_by`, `hpkg_path` (line 230), `file_count`, `activated_at`, and others. `hpkg_path` is only added; nothing in `src/kanso` reads it.
- `package_files` (lines 245–249): `(package_name, file_id, file_path)`, primary key `(package_name, file_id)`.
- `package_manifest` (line 255): `(package_name, path, kind, attr_name, attr_type_code, attr_value, seq)`, primary key `(package_name, path)`. `attr_value` is `TEXT`. One path can hold one attribute, and that attribute cannot be a binary icon.
- `applets` (lines 268–270): `(package, name, path)`, primary key `(package, name)`. Applets are not in the `ENABLE ROW LEVEL SECURITY` list.
- `applications` (lines 284–285): `(section, name, path, signature, icon, origin)`, primary key `(section, name)`.
- `files` (lines 63–87): `type`, `blob_uuid`, `blob_size`, `permissions` default 420 (0644), `link_target`.
- `file_attributes` (line 99): `(file_id, name, type_code, value BYTEA)`.

`package_resolvables` is specified in `docs/plan/lanes/G40-PKG-solver-vfs.md` (lines 50–53) and again in `PACKAGES.md` (line 222). It is not in either schema file. A search of `src/kanso` for the name returns nothing.

Seed rows (`Schema.ailang` lines 407–419) upsert `iceweasel`, `stylededit`, `mailhound`, and `jailprobe`. StyledEdit's seed is `binary_path = ''` and `has_binary = false`. The conflict clause at line 409 is:

```sql
ON CONFLICT (name) DO UPDATE
SET binary_path = '', display_name = EXCLUDED.display_name, has_binary = false
```

That runs on every boot. It is not insert-once. `activated_at` is not in the `UPDATE`, so a double-activation guard would survive, and `binary_path`, `display_name`, and `has_binary` would not. The activation PR changes every seed upsert so the `UPDATE` runs only `WHERE packages.kpac_path IS NULL`. When `kpac_path` is not null, the seed writes nothing.

`VFS_Schema_EnableRLS` (`Schema.ailang` lines 742–820) enables row security on `packages`, `package_manifest`, and `applications`. `app_user` is `SELECT`-only on those tables (lines 791–804 and 816–820). `FOR ALL` is granted to `ailang_system_role`. The table owner bypasses RLS. `files` allows `app_user` writes. `applets` are omitted from the `ENABLE ROW LEVEL SECURITY` list, so they are writable by omission today. `package_resolvables` does not exist yet.

Activation today (`FT_ActivateEntry`, `src/kanso/vfs/FileTree.ailang` lines 1771–1854):

```1771:1784:src/kanso/vfs/FileTree.ailang
Function.FT_ActivateEntry {
    Input: conn: Integer
    Input: package_name: Integer
    Input: entry: Integer
    Output: Integer
    Body: {
        path = Hash.Get(entry, "path")
        kind = Hash.Get(entry, "type")
        IfCondition EqualTo(path, 0) ThenBlock: { ReturnValue(-1) }
        IfCondition EqualTo(kind, 0) ThenBlock: { ReturnValue(-1) }
        is_dir = FT_StrEq(kind, "dir")
        is_file = FT_StrEq(kind, "file")
        kind_ok = BitwiseOr(is_dir, is_file)
        IfCondition EqualTo(kind_ok, 0) ThenBlock: { ReturnValue(-1) }
```

A symlink returns -1. The file branch inserts a `files` row and does not set `blob_uuid` or `blob_size`. It sets at most one attribute, then inserts `package_files`. An existing child fails (lines 1810–1815). `FileTree_ActivatePackage` (lines 1858–1903) always calls `FileTree_BeginTransaction` and `FileTree_Commit`, which are literal `BEGIN` and `COMMIT` (lines 1606–1626). PostgreSQL treats a nested `BEGIN` as a warning and the inner `COMMIT` commits the outer transaction. `kpac_activate` does not call `FileTree_ActivatePackage`. `FileTree_DeactivatePackage` (lines 1909–1967) deletes file ids through `FileTree_Delete`, longest path first, and sets `installed=false`, `file_count=0`, `activated_at=0`. `FileTree_Delete` refuses a non-empty directory (lines 817–833) and calls `UUID_Delete` immediately, still inside the open transaction (lines 837–846). Package deactivate does not call `FileTree_Delete`. Nothing in `src/kanso` inserts `package_manifest` from a package file. The comment above the table (lines 253–254) still says "hpkg reading fills this table; this schema does not unpack an archive."

`FileTree_ResolveMkdir` (lines 947–961) walks an absolute path from `/`, starting at byte 1. A relative TOC path does not resolve from the root. Manifest and activation paths are absolute. `FileTree_CreateLink` (`FileTreeEdit.ailang` lines 251–269) inserts `type = 'symlink'` and `link_target`. `FtK_IsLink` and `FtSrv_KindWord` treat a type that starts with `symlink` as a link.

Blob bytes, when something else writes them, live at `/data/blobs/{uuid}.blob`. `UUIDStore.base_path` is `/data/blobs/` and `suffix` is `.blob` (`src/kanso/vfs/UUIDStore.ailang` lines 49–51). `UUID_StorePath` (lines 215–261) concatenates those and does not check the text. The generator (lines 159–207) writes lowercase hex from `HexChars.table` (`0123456789abcdef`, lines 57–59), version 4 (byte 6), the RFC variant (byte 8), and the form `8-4-4-4-12` (36 characters plus a NUL). Activation uses that text. An uppercase uuid is a different blob name and is rejected. Init creates the directory (`Init.ailang` lines 1893–1894, `Rk_Mkdir("/data/blobs")`). `UUID_Create` (lines 269–305) writes the final path in place and has no 1 MiB cap. Activation does not call `UUID_Create`. It writes `{uuid}.blob.partial` and renames it to `{uuid}.blob` before `BEGIN`.

The socket protocol has a cap. `FileTreeServe.ailang` line 34 says a blob or attribute above 1 MiB is `ERR`. The read path enforces it: `offset + len > 1048576` returns `ERR` (line 759). The same cap is checked at lines 818, 877, 1137, and 1204. Package payloads must not be written or read through that socket.

`ExpanderRules.cpp` lines 74–75 map MIME `application/x-vnd.kanso-package` and extension `.hpkg` to `package list %s` and `package extract %s`. `%output_dir%` is a real Expander placeholder. There is no `package` tool in the Kanso build. This plan changes the source rule to `application/x-vnd.kanso-kpac` and `.kpac`. It does not claim a running image's Expander can list a KPac until that image contains the new rule and the `kpac` binary.

### Prior plans, and what this replaces

| Document | Still true | Replaced |
|---|---|---|
| `docs/plan/PORTS_DESIGN.md` §3 (lines 287–355) | Extract-plus-rows, no packagefs mount, base system is not a set of solvable packages. PR 6 selects stock libsolv and does not include `solv/repo_haiku.h`. The kernel sentence at lines 308–311 is partly stale: see the kernel section. The StyledEdit sizes at lines 376–383 (module 197,704, executable 18,312) are historical measurements, not the binaries in this tree. | hpkg v2 as the container. `package` CLI. hpkr repositories. Activation directories under `/var/kanso/packages`. |
| `docs/plan/PACKAGES.md` (PKG-002) | No install scripts. One database transaction. Member payloads are blobs rather than a copied tree per version. Unsigned is allowed. `kanso_base` is the image provider. | hpkg. The `/var/kanso/packages/...` directory layout. `pkgman`. Content-addressed hardlink activation. `kanso-pack` as a separate tool name. |
| `docs/plan/lanes/G40-PKG-solver-vfs.md` | Solver, when it exists, reads rows, not a mounted tree. Unsigned warns. System scope needs an administrator. No PAM, no polkit, no D-Bus, no sudo. | "hpkg stays" (line 15). hpkr remote repositories. Building a pool in the first PRs. The install window. G40 lines 87–91 say the helper uses glibc `crypt` against `/etc/shadow`. The tree did not implement that. Login compares `users.password_hash` with pgcrypto `crypt` (`Screen.ailang` line 847). `Pw_Sync` (`src/kanso/init/Passwd.ailang` lines 314–340) rewrites `/etc/passwd` and `/etc/group` and does not write `/etc/shadow`. |
| `docs/plan/lanes/G34-PORTS-kansoports-hpkg-vfs.md` | Ports tree is `~/Kanso-App-Store` (was `~/Kanso-Ports`). | Fork-and-convert every recipe. Port `src/kits/package` and `src/bin/package`. |
| `docs/plan/lanes/vfs/VFS-E-PACKAGE-ACTIVATION.md` | Transaction around visibility. `package_files` shape matches what shipped. | "hpkg stays". The file's lines 45–49 say payloads are not `files` rows with blobs. The phrase "no blob — these are metadata entries pointing to host files" is a paraphrase of those lines, not a quotation. `hpkg_path` as the container column. |

`src/haiku-upstream/src/kits/package/solver/Solver.cpp` line 30 `dlopen`s `libpackage-add-on-libsolv.so` and line 35 `dlopen`s `libpackage-add-on-libsolv_build.so`. `LibsolvSolver.cpp` line 20 includes `<solv/repo_haiku.h>`. That header is the Haiku libsolv fork. It is not a dependency of the Kanso build. `config/buildroot/configs/kanso_qemu_x86_64_defconfig` selects `BR2_PACKAGE_LIBSOLV` in PR 6. The pool calls stock libsolv. It does not include `solv/repo_haiku.h` and it does not port `LibsolvSolver.cpp`.

### Kernel, checked rather than assumed

`docs/plan/PORTS_DESIGN.md` lines 308–311 say a built `linux-6.6.18/.config` has pid, net, ipc, and uts namespaces and seccomp, and does not have `CONFIG_USER_NS`, `CONFIG_OVERLAY_FS`, `CONFIG_FUSE_FS`, `CONFIG_SQUASHFS`, or `CONFIG_EROFS_FS`. The fragments in this tree do not all match that sentence:

- `config/buildroot/board/kanso/qemu-x86_64/linux-sandbox.fragment` lines 10 and 16 set `CONFIG_OVERLAY_FS=y` and `CONFIG_FUSE_FS=y`. The comments say v1 does not mount an overlay, that `CONFIG_USER_NS` stays off, and that FileTree uses the kernel FUSE driver with no libfuse. The fragment does not emit `# CONFIG_USER_NS is not set`.
- `linux.fragment` enables ext4 and tmpfs (lines 77–84). No fragment under `config/buildroot` sets `CONFIG_SQUASHFS` or `CONFIG_EROFS_FS`.
- `docs/plan/FILETREE_KERNEL_VIEW.md` line 90 is the FUSE mount at `/users` and `/shared` only. Line 181 is the home-path paragraph (`HOME=/data/users/<name>` until the mount exists, then `/users/<name>`). It is not a second mount. The document's status line says that view is not built yet. `/usr` is the image filesystem.

KPac is read in userspace. It does not mount squashfs, erofs, overlay, or FUSE, whether or not those options are on. A container that only becomes visible by mounting a compressed filesystem is out of spec.

### Size of a normal package

`PORTS_DESIGN.md` lines 376–383 record older measurements (StyledEdit module 197,704 bytes, executable 18,312; ShowImage module 408,248). Those numbers are historical. They are not a conformance vector and they are not what this tree builds.

Measured 2026-12-14:

| File | Bytes |
|---|---:|
| `build/lib/kanso/apps/StyledEdit.so` | 675,808 |
| `build/kanso-bin/StyledEdit` | 20,992 |
| `build/lib/kanso/apps/ShowImage.so` | 1,462,792 |
| `build-guest/lib/kanso/apps/StyledEdit.so` | 738,744 |
| `build-guest/kanso-bin/StyledEdit` | 21,136 |
| `build-guest/lib/kanso/apps/ShowImage.so` | 1,564,456 |

ShowImage's dynamic module is already over the `FileTreeServe` cap of 1,048,576. The socket cannot be the install path even before any static-kit build. The ~5 MB figures in `PORTS_DESIGN.md` are a static-kit experiment. Static kits are not this project.

The StyledEdit KPac has exactly 11 TOC entries: the 8 shared-prefix directories listed in the worked example, 2 regular files, and 1 symlink. Of those, 3 are package-owned nodes (the two files and the symlink). The icon is an attribute on the executable, not an extra member. The hard cap is 32768 TOC entries. Iceweasel and Mail Hound need about 8700, directories included. That cap is a bound on a corrupt count. It is not an estimate of a normal package.

Buildroot already builds zlib, zstd, and OpenSSL for the image (`config/buildroot/package/kanso/kanso.mk` lines 63–64: `icu zlib zstd openssl ...`). `libkpac` links `libzstd` and `libcrypto`. It does not use `ZstdCompressionAlgorithm` in the support kit: that file compiles its zstd calls only under `ZSTD_ENABLED`, and no CMake file in this tree defines that macro.

## Goals and non-goals

### Goals

- A frozen v1 byte layout a reader and a writer can implement without inventing a field, a checksum coverage, a zstd rule, an exit code, a CMake argument, an extract behavior, or a stage-walk rule.
- A CMake pack step that stages an existing app and runs the CLI. The CMake file does not write container bytes and does not run `ln` against the live system.
- A CLI that can create, inspect, list, extract, and verify checksums with no root and no VFS.
- Activation that stores `files.blob_uuid` for every regular file, including symlink members, inside one transaction that does not call `FileTree_ActivatePackage`.
- Resolvable rows a later libsolv pool can ingest without `repo_haiku.h`.

### Non-goals

Implementing any of this in the current change. Converting the Kanso-Ports `.recipe` files (about 2000). packagefs, `package_daemon`, `pkgman`, the Haiku package kit, rewriting libsolv, an hpkr repository index, a GUI, home-scope install, a certificate authority, generating the package key, teaching `kpac verify` to reject a bad signature, static-linking the kits, the OS installer, DriveSetup, booting QEMU, editing `src/haiku-upstream`, packaging Wine. Iceweasel, Mail Hound, and jailprobe stay on `binary_path` until a later package exists. The base system (glibc, the kits that are in the image, the kernel, Init) is not a set of KPac units.

## Proposed design

### Names and versions

- Format version is **1**, or **2** when the archive has a fetched member (TOC kind 4). Magic must be `KPAC`. Any other `format_version`, any other `header_size`, or a bad magic is `KPAC_ERR_FORMAT` (exit 3). `kpac_open` accepts 1 and 2. `kpac_open_max(path, 1, &pkg)` is a v1 reader and refuses version 2 with `KPAC_ERR_FORMAT`. A version 2 archive with no fetched member, or a version 1 archive that contains one, is `KPAC_ERR_FORMAT`. There is no second public error enum. The names `KPAC_E_VERSION`, `KPAC_E_HEADER`, `KPAC_E_FLAGS`, `KPAC_E_FORMAT`, `KPAC_E_CHECKSUM`, and `KPAC_E_META` are not an API. The mapping table in the CLI section is the only exit set.
- `kanso_base` version for this spec is **`2026.4`** (`YYYY.Q`, fourth quarter of the document date). Every package `kpac create` writes requires `kanso_base >= 2026.4`. The image is the provider. v1 writes the requirement and does not solve it. The later solver PR inserts the matching `provides` row. No KPac provides or replaces `kanso_base`. Create rejects those two records with `KPAC_ERR_META`. A reader rejects them with `KPAC_ERR_FORMAT`. A `requires`, `conflicts`, or `supplements` record that names `kanso_base` is legal. The worked example contains both `provides stylededit = 1.0.0` and `requires kanso_base >= 2026.4`.
- Identity name, version, architecture, and summary are fields inside the file. They are not inferred from the filename. Renaming `stylededit-1.0.0-x86_64.kpac` does not change `kpac info`.
- Package file name, when CMake chooses one: `<name>-<version>-<arch>.kpac`, for the example `stylededit-1.0.0-x86_64.kpac`.
- The identity name `system` is rejected. The identity name `kanso_base` is rejected. `origin = 'system'` stays reserved for Init.
- MIME type: `application/x-vnd.kanso-kpac`. Extension: `.kpac`.
- `packages.kpac_path` is a text column. v1 does not store the archive as a `files` node and does not store the archive bytes as a blob. The string, when the caller does not pass one, is `/usr/share/kanso/packages/<name>-<version>-<arch>.kpac` (`B_SYSTEM_PACKAGES_DIRECTORY` plus the file name). Member payloads are the only blobs.

### On-disk layout

Little-endian. Unsigned integers. No implicit padding. Strings in the container are length-prefixed and are not NUL-terminated. Offsets are from the first byte of the file.

```mermaid
flowchart LR
  H["Header 176 bytes"]
  I[Identity]
  T[TOC]
  R[Resolvables]
  A[Applets]
  P[Per-file payloads]
  S[Optional KSIG]
  H --> I --> T --> R --> A --> P --> S
```

Writers emit sections in that order with no gaps and no overlap. A zero-count section and a zero-length payload do not occupy a range and store offset 0. Identity is never empty, so it always occupies a range. The union of the occupied half-open ranges is `[0, file_size)`.

Occupied ranges, in order:

1. Header `[0, 176)`.
2. Identity `[identity_offset, identity_offset + identity_bytes)`. `identity_bytes > 0`.
3. TOC, only when `toc_count > 0`: `[toc_offset, toc_offset + toc_bytes)`.
4. Resolvables, only when `resolvable_count > 0`.
5. Applets, only when `applet_count > 0`.
6. Each TOC entry with `payload_size > 0`, in TOC order: `[payload_offset, payload_offset + payload_size)`.
7. The signature block when `KPAC_F_SIGNATURE` is set. It starts at `signature_offset` and ends at `file_size`.

A reader checks that each stored offset equals the cursor below. Adding a u64 length that would wrap is `KPAC_ERR_FORMAT`. A zero-length payload uses `payload_offset = 0` and does not collide with the header, because `[0, 0)` occupies nothing.

Cursor algorithm, starting at 176:

1. `identity_offset` must equal 176. Add `identity_bytes`.
2. If `toc_count > 0`, `toc_offset` must equal the cursor and the reader adds `toc_bytes`. Otherwise `toc_offset` and `toc_bytes` are both 0.
3. The same rule for resolvables, then applets.
4. For each TOC entry in order: if `payload_size > 0`, `payload_offset` must equal the cursor and the reader adds `payload_size`. If `payload_size` is 0, `payload_offset` must be 0.
5. If the signature flag is set, `signature_offset` must equal the cursor and the block must end at `file_size`. If the flag is clear, the cursor must equal `file_size` and `signature_offset` must be 0. Flag set with `signature_offset = 0`, or flag clear with `signature_offset != 0`, is `KPAC_ERR_FORMAT`.

#### Header

`header_size` for version 1 and version 2 is exactly 176. Version 2 does not move a header field.

| Offset | Size | Type | Field |
|---:|---:|---|---|
| 0 | 4 | bytes | Magic `4B 50 41 43` (`KPAC`) |
| 4 | 2 | u16 | `format_version` = 1, or 2 when any TOC kind is 4 |
| 6 | 2 | u16 | `header_size` = 176 |
| 8 | 4 | u32 | `flags` |
| 12 | 4 | u32 | `toc_count` |
| 16 | 8 | u64 | `toc_offset` |
| 24 | 8 | u64 | `toc_bytes` |
| 32 | 4 | u32 | `resolvable_count` |
| 36 | 4 | u32 | `applet_count` |
| 40 | 8 | u64 | `resolvable_offset` |
| 48 | 8 | u64 | `resolvable_bytes` |
| 56 | 8 | u64 | `applet_offset` |
| 64 | 8 | u64 | `applet_bytes` |
| 72 | 8 | u64 | `identity_offset` (176) |
| 80 | 8 | u64 | `identity_bytes` |
| 88 | 8 | u64 | `signature_offset` (0 if and only if the signature flag is clear) |
| 96 | 8 | u64 | `payload_bytes` (sum of every member `payload_size`) |
| 104 | 2 | u16 | `compression` (0 or 1; see below) |
| 106 | 2 | u16 | `net`. `0` network allowed, `1` no network. Any other value is `KPAC_ERR_FORMAT` |
| 108 | 4 | u32 | `reserved1` = 0 |
| 112 | 32 | bytes | `header_sha256` |
| 144 | 32 | bytes | `body_sha256` |
| 176 | | | end of header |

`header_sha256` is SHA-256 of bytes `[0, 176)` with both digest fields zeroed while hashing (bytes 112 through 175 inclusive). The on-disk field holds that digest. `body_sha256` is SHA-256 of every byte after the header up to, but not including, the signature: `[176, signature_offset)` when the signature flag is set, otherwise `[176, file_size)`. That range is the identity, the TOC, the resolvables, the applets, and the compressed or stored payload bytes. A reader verifies `body_sha256` before trusting a path, a resolvable, an applet, or an attribute. Per-file `payload_sha256` is then checked on the uncompressed bytes. A mismatch of either digest is `KPAC_ERR_CHECKSUM`. `kpac info` prints the stored per-file digest and does not recompute either hash.

`net` is the package's network capability. `0` is the default jail with network. `1` is no file jail and an empty network namespace. The store shows `net` or `no net` from this field before install. The launch profiles are `docs/plan/KPAC_LAUNCH.md`.

Any non-zero reserved field is `KPAC_ERR_FORMAT`. That includes `reserved1` and every reserved `u16` in an attribute, resolvable, or applet record. `net` is not a reserved field.

Flags:

| Bit | Mask | Name | Meaning |
|---|---|---|---|
| 0 | `0x00000001` | `KPAC_F_SIGNATURE` | A `KSIG` block is present at `signature_offset` and ends at EOF |
| 1–31 | | | Must be 0. Any set bit is `KPAC_ERR_FORMAT`. The reader does not look at the TOC |

A clear signature flag is a valid v1 file for `kpac verify` and for library activation. It is not a format error. The release-image helper refuses it. See the signature section.

`compression` is a format selector, not a hint:

- `0`: every TOC entry has `entry_compression = 0`.
- `1`: at least one TOC entry has `entry_compression = 1`, and other entries may be 0. Empty regular files stay stored (`entry_compression = 0`) even when the header is 1.
- Any other value is `KPAC_ERR_FORMAT`.
- Header 0 together with any `entry_compression = 1` is `KPAC_ERR_FORMAT`. Header 1 together with no `entry_compression = 1` is `KPAC_ERR_FORMAT`.

A count of zero uses offset 0 and length 0. A non-zero count with a zero length, or a length that does not match the bytes the records consume, is `KPAC_ERR_FORMAT`. `payload_bytes` must equal the sum of `payload_size`.

#### Identity

Always present. Not inferred from the filename and not inferred from "the" provides row. The self-provides row must match these fields, and the fields are authoritative for `kpac info` and for `packages.name`.

| Size | Type | Field |
|---:|---|---|
| 2 | u16 | `name_len` (1..128) |
| 2 | u16 | `version_len` (1..64) |
| 2 | u16 | `arch_len` (6) |
| 2 | u16 | `summary_len` (1..200) |
| `name_len` | bytes | name |
| `version_len` | bytes | version |
| `arch_len` | bytes | architecture |
| `summary_len` | bytes | summary |

A version 1 archive ends at the summary, or, for `kind cli` and `kind lib`, continues with a u16 length of 3 and the bytes `cli` or `lib`. Trailing bytes after that are `KPAC_ERR_FORMAT`.

A version 2 archive is `kind cli` and continues after those three bytes:

| Size | Type | Field |
|---:|---|---|
| 1 | u8 | `cpu_level`: 0 any x86-64, 2 x86-64-v2, 3 x86-64-v3. Any other value is `KPAC_ERR_FORMAT` |
| 2 | u16 | launch count, 1..16 |
| 2 | u16 | environment-line count, 0..32 |
| per launch | | u16 command length, u16 exec-path length, u16 state-folder length, then those bytes |
| per env line | | u16 length, then the `NAME=VALUE` bytes |

The command is 1..64 of letters, digits, `.`, `_`, `+`, `-`. The exec path is absolute: `/` plus a TOC path. The state folder is one component (`.grok`, `.claude`), not `.` or `..`. An environment name matches `[A-Za-z_][A-Za-z0-9_]*` and the value has no control byte. The walk consumes exactly `identity_bytes`. `cli`, `cpu`, and `env` without a fetched member stay out of the file: create returns `KPAC_ERR_META`, so a version 1 identity does not grow this tail.

- Name grammar: `[A-Za-z0-9][A-Za-z0-9_.:/+-]{0,127}`. The names `system` and `kanso_base` are `KPAC_ERR_FORMAT` on read and `KPAC_ERR_META` on create.
- Version grammar: `[0-9][A-Za-z0-9.+:~_-]{0,63}`. v1 writers use dotted forms (`1.0.0`, `2026.4`).
- Architecture is the six bytes `x86_64` and nothing else (`paths.cpp` line 36, `kArch`).
- Summary is UTF-8, 1..200 bytes, and contains no TAB, no newline, and no NUL.

A reader returns `KPAC_ERR_FORMAT` unless at least one resolvable has kind provides (`1`), op `=` (`1`), name equal to the identity name, and version equal to the identity version.

#### Table of contents

Entries are packed back to back. `toc_bytes` is the exact sum. `toc_count` is the number of entries. The walk consumes exactly `toc_bytes` or the reader returns `KPAC_ERR_FORMAT`.

Fixed prefix, 70 bytes, then variable tails:

| Offset in entry | Size | Type | Field |
|---:|---:|---|---|
| 0 | 2 | u16 | `path_len` |
| 2 | 1 | u8 | `kind` (1 directory, 2 regular file, 3 symlink, 4 fetched file; any other value is `KPAC_ERR_FORMAT`) |
| 3 | 1 | u8 | `entry_compression` (0 or 1; must be 0 for a directory, a symlink, and an empty regular file) |
| 4 | 4 | u32 | `mode` |
| 8 | 8 | u64 | `raw_size` |
| 16 | 8 | u64 | `payload_offset` |
| 24 | 8 | u64 | `payload_size` |
| 32 | 4 | u32 | `attr_count` |
| 36 | 2 | u16 | `link_len` |
| 38 | 32 | bytes | `payload_sha256` |
| 70 | `path_len` | bytes | path |
| 70+`path_len` | `link_len` | bytes | symlink target |
| then | `attr_count` times | | attributes |

`payload_sha256` is SHA-256 of the uncompressed payload. Directories and symlinks store 32 zero bytes, `raw_size` 0, `payload_offset` 0, `payload_size` 0, and `link_len` 0 except a symlink, whose `link_len` is the target length.

A fetched member (kind 4) stores no payload. `payload_size` and `payload_offset` are 0, `entry_compression` is 0, and `raw_size` is the declared download size (1 .. 512 MiB). That size is not added to the 1 GiB sum of stored-member `raw_size`, and it is not the archive `payload_bytes`. `payload_sha256` is the pinned SHA-256 of the file the device downloads later. The link tail is the https URL (1..2048 bytes), not a symlink target, and `check_links` does not resolve it. The URL is inside the TOC, so `body_sha256` and the owner's signature cover it. An http URL, a URL with userinfo, a zero digest, or a size above 512 MiB is `KPAC_ERR_FORMAT` on read and `KPAC_ERR_META` on create. `kpac extract --member` on a fetched path is `KPAC_ERR_USAGE`: the bytes are not in the archive. `kpac extract --dest` creates the parent directories and skips the fetched file.

`mode` may set only bits 0..8 (mask `0777`). Any other bit, including setuid, setgid, and sticky, is `KPAC_ERR_FORMAT`. The writer stores `st_mode & 0777` from the stage inode. It does not rewrite a mode to `0755`, `0644`, or `0777`. The recorded mode is what extract applies, and what activation applies to a package-owned node. Blob files on disk are `0600` regardless of `mode`.

Path rules, checked by the writer and again by the reader. A violation is `KPAC_ERR_FORMAT` on read and on create:

- Length 1..1024. No NUL, TAB, newline, or backslash.
- Relative. No leading `/`.
- No empty component, no component `.`, no component `..`, no component longer than 255 bytes.
- UTF-8. Reject over-long encodings, surrogate code units, and embedded NUL.
- A directory TOC entry exists for every parent. Parents appear before children. The archive root is not an entry.
- No duplicate paths.

Symlink target (`link_len` 1..1024). The target contains no NUL, no TAB, and no newline, so the `member` record can place it in the last field without quoting. The target is the raw byte string, not a payload and not a file. The writer does not call `ln` and does not create the link on the host.

Lexical resolution, and no further following:

- If the target begins with `/`, the candidate starts empty and the rest of the target is the component list. The target `/` is `KPAC_ERR_FORMAT`. A second leading slash is an empty component and is `KPAC_ERR_FORMAT`.
- Otherwise the candidate starts as the symlink's directory (its TOC path with the last component removed; a symlink whose path has no slash starts empty).
- Split the remainder on `/`. An empty component is `KPAC_ERR_FORMAT`. `.` is skipped. `..` removes one candidate component; removing a component from an empty candidate is `KPAC_ERR_FORMAT`. Any other component is appended, separated by `/` when the candidate is already non-empty.
- The candidate must equal exactly one TOC path. A string prefix of a member is not enough. A target that does not resolve to a member is `KPAC_ERR_FORMAT`.

`usr/share/kanso/apps/StyledEdit` → `../../../bin/StyledEdit` resolves to `usr/bin/StyledEdit`. That is legal when that member exists. `/etc/passwd` resolves to `etc/passwd` and is rejected. `/usr/lib/kanso/libbe.so` is rejected. Base libraries stay on the image's dynamic linker path. They are not members and they are not package symlinks.

Attributes, `attr_count` of them (0..64). A member with no `attr` lines in the metadata has `attr_count` 0. `kpac create` does not call `getxattr` and does not open an ELF or an rsrc file.

| Size | Type | Field |
|---:|---|---|
| 2 | u16 | `name_len` (1..255) |
| 2 | u16 | reserved, must be 0 |
| 4 | u32 | `type_code` |
| 4 | u32 | `value_len` (0..1048576) |
| `name_len` | bytes | name |
| `value_len` | bytes | value |

`type_code` is the integer `file_attributes.type_code` stores, written little-endian. MIME string `B_MIME_STRING_TYPE` is `0x4D494D53` (`MIMS`). On disk those four bytes are `53 4D 49 4D`. The value does not carry a leading type-code prefix. `AppList_Attr` (`AppList.ailang` lines 53–80) strips a 4-byte prefix from Linux xattrs named `user.kanso.<name>`. That prefix is a property of the Linux xattr encoding used by `kpac extract --dest`. It is not part of the TOC value and it is not part of `file_attributes`.

Names are the Tracker names (`BEOS:TYPE`, `BEOS:APP_SIG`, `BEOS:ICON`, `BEOS:MINI_ICON`, `BEOS:APP_FLAGS`, `BEOS:APP_VERSION`, `BEOS:L:STD_ICON`, `BEOS:M:STD_ICON`) with no `user.kanso.` prefix. Any other name that passes the length and character rules is also stored. Duplicate attribute names on one member are `KPAC_ERR_FORMAT`.

`FileTree_SetAttr` (`FileTree.ailang` lines 1107–1133) inserts `(file_id, name, type_code, value BYTEA)`. Activation passes the KPac fields through unchanged.

#### Payload

One frame per regular file. Not one stream for the archive.

- `entry_compression = 0`: the `payload_size` bytes at `payload_offset` are the file. `payload_size` must equal `raw_size`.
- `entry_compression = 1`: those bytes are exactly one zstd frame (RFC 8878) and nothing else.

Writer, for every non-empty regular file: compression level 3, `ZSTD_c_checksumFlag` set, `ZSTD_c_contentSizeFlag` set, `ZSTD_c_windowLog` set to 23 (an 8 MiB window). Empty regular files are stored, not framed. There is no CLI switch and no CMake argument for another level.

Reader:

- Set `ZSTD_d_windowLogMax` to 23. A frame whose window log is above 23 is `KPAC_ERR_FORMAT`.
- `payload_size` is exactly one frame. `ZSTD_findFrameCompressedSize` equals `payload_size`. A trailing byte or a second frame is `KPAC_ERR_FORMAT`.
- The frame header's content size equals `raw_size`. `ZSTD_CONTENTSIZE_UNKNOWN` or `ZSTD_CONTENTSIZE_ERROR` is `KPAC_ERR_FORMAT`. A decompressed length other than `raw_size` is `KPAC_ERR_FORMAT`.
- The frame header must request a content checksum. A frame with that bit clear is `KPAC_ERR_FORMAT`.
- A decode error whose zstd code is the content checksum (`ZSTD_error_checksum_wrong`) is `KPAC_ERR_CHECKSUM`.
- After a successful decode, SHA-256 of the `raw_size` bytes must equal `payload_sha256`. A mismatch is `KPAC_ERR_CHECKSUM`.
- The reader does not inspect or require level 3.
- The reader does not allocate the output until `raw_size` and `payload_size` have been checked against the limits and against the file size. The output buffer is exactly `raw_size` bytes.

Per-file frames are the v1 choice because `kpac extract` of one member seeks to `payload_offset` and inflates one frame, and activation of one member writes one `/data/blobs/{uuid}.blob` without decoding its neighbors. A single concatenated stream would make both operations sequential.

Empty regular files use `entry_compression = 0`, `raw_size = 0`, `payload_size = 0`, `payload_offset = 0`, and SHA-256 of the empty input (`e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`). That digest is not the 32 zero bytes a directory stores.

#### Resolvables

These are records, not a `.PackageInfo` text blob. Upstream libsolv can turn each record into a reldep (`pool_str2id` + `pool_rel2id` + `repo_add_idarray` on `SOLVABLE_PROVIDES`, `SOLVABLE_REQUIRES`, `SOLVABLE_CONFLICTS`, `SOLVABLE_OBSOLETES` for replaces, `SOLVABLE_SUPPLEMENTS`) using libsolv's default EVR. No `repo_haiku.h`, no Haiku compatible-version operator, no `.PackageInfo` parser.

Fixed prefix, 8 bytes:

| Size | Type | Field |
|---:|---|---|
| 1 | u8 | `kind`: 1 provides, 2 requires, 3 conflicts, 4 replaces, 5 supplements. Any other value is `KPAC_ERR_FORMAT` |
| 1 | u8 | `op`: 1 `=`, 2 `>=`, 3 `>`, 4 `<=`, 5 `<`, 6 `!=`. Any other value is `KPAC_ERR_FORMAT` |
| 2 | u16 | `name_len` (1..128) |
| 2 | u16 | `ver_len` (1..64) |
| 2 | u16 | reserved, must be 0 |
| `name_len` | bytes | name |
| `ver_len` | bytes | version |

Name and version use the identity grammars. A provides or replaces record whose name is `kanso_base` is `KPAC_ERR_FORMAT` on read and `KPAC_ERR_META` on create. The worked example is:

```
provides  stylededit  =   1.0.0
requires  kanso_base  >=  2026.4
```

`conflicts`, `replaces`, and `supplements` use the same record. v1 packages of first-class apps have none unless the CMake call lists them. The walk consumes exactly `resolvable_bytes`.

#### Applets

Fixed prefix, 8 bytes:

| Size | Type | Field |
|---:|---|---|
| 2 | u16 | `section_len` (1..64) |
| 2 | u16 | `menu_len` (1..128) |
| 2 | u16 | `path_len` (1..1024) |
| 2 | u16 | reserved, must be 0 |
| `section_len` | bytes | section |
| `menu_len` | bytes | menu name |
| `path_len` | bytes | absolute exec path |

Section is one of `Internet & Networking`, `Graphics & Media`, `Productivity`, `Development`, `Games`, `Utilities`, `System`, `Preferences`, `Desktop applets`, `Demos`. `Development`, `Games` and `Utilities` are new in R4: an older kpac refuses a package that names one. Any other section is `KPAC_ERR_FORMAT`. Those strings are the directory names `kanso-deskbar-links.sh` writes into `applications.tab`, which is what `applications.section` stores. The categories file's tokens (`applications`, `applets`, `preferences`, `demos`, `skip`) are an input to that script, not the column value. `skip` is not a KPac section.

Menu name: UTF-8, no TAB, no newline, no NUL. Spaces are allowed in the binary record because `AppList.ailang` splits on tabs, not spaces. The CMake helper in v1 still passes a single token, matching the awk in `kanso-deskbar-links.sh` lines 48–52, which keeps only `$3`. `Desktop applets` is a section, not a menu name.

Exec path: absolute, equals `/` plus the path of a regular-file member, and that member's mode has at least one of the execute bits (`0111`) set. For the current app layout the path is `/usr/bin/<OUTPUT_NAME>`. It is not `/usr/lib/kanso/bin/<OUTPUT_NAME>` and it is not `/boot/system/apps/...`. The walk consumes exactly `applet_bytes`.

#### Signature block

Present only when `KPAC_F_SIGNATURE` is set.

| Offset in block | Size | Field |
|---:|---:|---|
| 0 | 4 | Magic `4B 53 49 47` (`KSIG`) |
| 4 | 2 | `sig_version` u16. Must be 1. Any other value is `KPAC_ERR_FORMAT` |
| 6 | 2 | `algorithm` u16. Must be 1 (Ed25519, 64-byte signature). Any other value is `KPAC_ERR_FORMAT` |
| 8 | 2 | `key_id_len` u16 (0..32) |
| 10 | 2 | `sig_len` u16. Must be 64 when `algorithm` is 1 |
| 12 | `key_id_len` | key id, opaque |
| 12+`key_id_len` | `sig_len` | signature |

The signed message is the file bytes in `[0, signature_offset)`. `kpac verify` and library `kpac_activate` store the block and report it. They do not verify it. A missing block (flag clear, file ends at the last section) is a valid file for those two. `kpac verify` still returns success when the checksums match. Both print a warning to stderr and do not change the exit status:

- flag clear: `kpac: <file>: no signature; installing anyway`
- flag set, block well-formed: `kpac: <file>: signature present, not enforced`

A set flag with a bad magic, a truncated block, a `sig_version` other than 1, an `algorithm` other than 1, or a block that does not end at EOF is `KPAC_ERR_FORMAT`. That is a corrupt file, not an unsigned file. The signature warning is printed only after the header has been accepted far enough to know the flag. A format error before that prints no signature warning. There is no certificate authority.

##### `kpac sign`

`kpac sign --key FILE ARCHIVE` appends a trailer. `FILE` is a passphrase-protected PKCS#8 PEM Ed25519 private key. The command reads it with OpenSSL libcrypto (`EVP`). It does not run the `openssl` program. The passphrase is not an argument and not an environment variable. When stdin is a terminal, the command reads it with echo off. When stdin is not a terminal, it reads one line from stdin. The passphrase is not written to the log or to stderr.

A bad passphrase, or a key that is not an Ed25519 PKCS#8 PEM, returns `KPAC_ERR_IO` and leaves the archive unchanged. An archive that already has `KPAC_F_SIGNATURE` set returns `KPAC_ERR_META` and is left unchanged.

The key id written into the trailer is the 19 bytes `kanso-packages-2026`. There is no switch to choose another id. `sig_version` is 1, `algorithm` is 1, `key_id_len` is 19, and `sig_len` is 64. `signature_offset` becomes the file size before the trailer, and the flag is set. `header_sha256` is recomputed. `body_sha256` does not change: its range is still `[176, signature_offset)`. The private key is not in this repository. This document does not generate one.

##### The public key, and when the helper checks

The key id is `kanso-packages-2026`. The public key is 32 raw bytes at `/usr/share/kanso/keys/kanso-packages-2026.pub`. Those bytes are already in the tree at `config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/usr/share/kanso/keys/kanso-packages-2026.pub`. Their SHA-256 is `c59825f50abbdf927df612060c3786b28fd8b043627d2269076065c84424f5c1`. The `.pub.pem` beside that file is the same public key for people. The helper reads the raw file, not the PEM.

The helper's check is on when that path exists and is exactly 32 bytes. The release image installs this file, so the check is on there. A missing file leaves the check off: the helper does not return status 11, and activation still commits with `trust` of `unsigned` or `present`. A file that is present and is not exactly 32 bytes is status 11. The helper verifies with libcrypto (`EVP`) and does not run the `openssl` program.

When the check is on, the helper does this before `kpac_activate`:

- A clear flag is an unsigned package. Status 11. No blob is written.
- A corrupt trailer stays `KPAC_ERR_FORMAT` (status 3). It is not status 11.
- A well-formed trailer whose key id is not the 19 bytes `kanso-packages-2026` is a verify failure. Status 11. It is not a format error.
- A well-formed trailer with that key id whose signature does not verify over `[0, signature_offset)` is status 11.
- A signature that verifies is accepted. After `kpac_activate` commits, the helper sets `packages.trust` to `verified`.

Status 11 is helper-only. The reply line is `kpac-activate: signature required`. `kpac_status` stays 0 through 6. Library `kpac_activate` still writes only `unsigned` or `present`. `trust` is not a field of `kpac_activate_opts`. The helper's update is what stores `verified`.

`kpac_helper_have_key` still returns 0. This section specifies the check. It does not implement it.

The administrator password answers who may install. The query is in the helper section (`users.password_hash`, `is_admin`). The signature answers where the package came from. `docs/plan/SANDBOX.md` and `docs/plan/GROK_INSTALLERS.md` keep the rule that installing an application is not permission to access everything. `docs/plan/PACKAGES.md` keeps two rules: a signature proves who built the package, and a signature is not a privilege. What the package may do is decided by where it is installed and by who approved it. A password alone does not show where the file came from.

#### Limits

A reader rejects the file before allocating the payload when any limit is exceeded. Exceeding a limit is `KPAC_ERR_FORMAT`.

| Item | Maximum |
|---|---|
| `toc_count` | 32768 |
| `resolvable_count` | 256 |
| `applet_count` | 64 |
| attributes on one member | 64 |
| path, exec path | 1024 bytes |
| path component | 255 bytes |
| symlink target | 1024 bytes |
| attribute name | 255 bytes |
| attribute value | 1,048,576 bytes |
| `raw_size` of one stored member | 256 MiB (268,435,456) |
| `raw_size` of one fetched member | 512 MiB (536,870,912), not counted in the sum below |
| sum of stored-member `raw_size` | 1 GiB |
| fetched-member URL | 2048 bytes |
| `cli` lines in one archive | 16 |
| `env` lines in one archive | 32 |
| container file size | 1280 MiB |

32768 is the hard cap. The StyledEdit package is 11 TOC entries, 3 of them owned. Iceweasel and Mail Hound are about 8700. The cap is not a description of those packages.

#### What a KPac does not contain

- A packagefs union layout (`apps/`, `bin/` relative to `/boot/system`, or any path whose meaning depends on a mount).
- Users, groups, or a global-writable directory list.
- Post-install, pre-uninstall, or any other script.
- An hpkr repository index, a `repo.minisig`, or a package checksum attribute that only makes sense next to an index.
- A `.PackageInfo` text document.
- `freshens`, package groups, or Haiku `_haiku` / `.self` system-package names.
- Device nodes, FIFOs, sockets, or hard-link members. If the stage contains two names for one inode, the writer emits two regular files with the same bytes. v1 does not content-address blobs.
- The package name, version, architecture, or summary in the filename only. Those four values are the identity section.

#### Reader algorithm

1. Read 8 bytes. Magic must be `KPAC` and `format_version` must be 1 or 2, and not above the reader's maximum (`kpac_open` uses 2; `kpac_open_max(path, 1, &pkg)` uses 1). Otherwise return `KPAC_ERR_FORMAT` and stop. After the TOC, version 2 must contain at least one kind-4 member and version 1 must contain none.
2. Read the rest of the 176-byte header. `header_size` must be 176. Recompute `header_sha256` with bytes 112..175 treated as zero. Check flags, `compression`, and reserved fields.
3. Check the cursor rules and the limits. Recompute `body_sha256` over `[176, signature_offset)` or `[176, file_size)` before trusting any path.
4. Walk the identity, then the TOC, using only the lengths in the records. Stop with `KPAC_ERR_FORMAT` if a walk does not consume exactly the section length, or if a path, mode, kind, attribute, or target breaks a rule above.
5. Walk resolvables and applets the same way. Check the self-provides row against the identity.
6. For verify, extract, or activate, decode each requested frame under the zstd rules and compare `payload_sha256`. `kpac info` and `kpac list` do not decode and do not recompute hashes.

### Metadata file

CMake writes the base file at configure time with `file(WRITE)`, next to the stage directory and not inside it, so it is not a member. `file(GENERATE)` is not used. UTF-8, LF line endings, every line including the last ends in `\n`. A line whose first non-space character is `#`, and empty lines, are ignored.

`name`, `version`, `architecture`, `summary`, `provides`, `requires`, `conflicts`, `replaces`, `supplements`, and `net` are single-space separated. `summary` is the rest of the line after one space and is 1..200 bytes with no TAB, no newline, and no NUL. `applet` and `attr` are TAB-separated. The example is the file `kpac create` reads: the configure-time base plus the `attr` lines `kpac rsrc-attrs` appended at build time. The hex value is the raw bytes of `application/x-vnd.Kanso-StyledEdit` after `rsrc-attrs` drops the one trailing NUL kanso-rc stores on `BEOS:APP_SIG`. It is a grammar example, not a golden archive.

```
name stylededit
version 1.0.0
architecture x86_64
summary StyledEdit
provides stylededit = 1.0.0
requires kanso_base >= 2026.4
conflicts someother = 1.0.0
replaces oldname = 0.9.0
supplements tracker = 1.0.0
net yes
applet	Applications	StyledEdit	/usr/bin/StyledEdit
attr	usr/bin/StyledEdit	BEOS:APP_SIG	4d494d53	6170706c69636174696f6e2f782d766e642e4b616e736f2d5374796c656445646974
```

`architecture` must be the line `architecture x86_64`. At least one `provides` line must be exactly `provides <name> = <version>` with one space on each side of `=`, matching the `name` and `version` lines. A `requires` line exactly `requires kanso_base >= 2026.4` is required. A `provides` or `replaces` of `kanso_base`, or a name of `system` or `kanso_base`, is `KPAC_ERR_META`. Unknown directives are `KPAC_ERR_META`.

`net` is optional and appears at most once. The line is `net yes` or `net no`. A missing line stores header `net` `0`. `net no` stores `1`. Any other value, or a second `net` line, is `KPAC_ERR_META`. `kpac info --human` prints `Network: yes` or `Network: no`. The store shows that value before install.

`fetch`, `cli`, `cpu`, and `env` describe a command-line package whose program is downloaded at install. They require `kind cli`. A fetched member is not a file in the stage directory. Create adds the TOC entry and any missing parent directories (`0755`). The stage may already contain those directories. A path that already names a member is `KPAC_ERR_META`.

```
fetch	<relative TOC path>	<octal mode>	<64 lowercase hex>	<size bytes>	<https URL>
cli	<command>	<absolute exec path>	<state folder>
cpu x86-64-v2
env	NAME=VALUE
```

`fetch` and `cli` and `env` are TAB-separated. `cpu` is one space and then `x86-64-v2` or `x86-64-v3`. A missing `cpu` line stores level 0. The exec path is `/` plus the fetched member's TOC path, and that member's mode has an execute bit. The state folder is one component. Each of these lines without a `fetch` line is `KPAC_ERR_META`. An archive that has a `fetch` line is format version 2. An archive that does not is format version 1, including a `kind cli` package whose program is a file under `usr/bin` or `bin`.

`applet` is four TAB-separated fields and no extra field: the keyword, the section, the menu name, the exec path. The TAB is required so `Desktop applets` is one field.

`attr` is the only attribute input `kpac create` reads. Five TAB-separated fields, no extra field:

```
attr \t <relative TOC path> \t <attribute name> \t <8 lowercase hex digits> \t <even-length lowercase hex, empty allowed> \n
```

The hex fields contain no spaces and no uppercase. The type-code field is the integer `type_code` as exactly eight lowercase hex digits. `MIMS` (`0x4D494D53`) is the characters `4d494d53`. The on-disk TOC still stores that integer little-endian (`53 4D 49 4D`). The value field decodes to the raw attribute bytes. An empty value field is `value_len` 0. An odd number of digits, uppercase hex, or a value longer than 1,048,576 bytes is `KPAC_ERR_META`. The path must be the TOC path of a member the stage produced. A duplicate `(path, attribute name)` in the metadata file is `KPAC_ERR_META`. A stage file with no `attr` line has `attr_count` 0.

Create replaces an existing `--output` regular file (`O_CREAT|O_TRUNC|O_WRONLY`). If `--output` exists and is not a regular file, create returns `KPAC_ERR_IO`.

### `kpac rsrc-attrs`

StyledEdit's signature and icon are in the `.rsrc` file that `objcopy` copies into `.kanso.rsrc`. They are not xattrs at pack time. `kpac create` does not parse that file. An explicit pack step does:

```text
kpac rsrc-attrs --rsrc PATH --member REL
```

`PATH` is the rsrc file (`${CMAKE_BINARY_DIR}/rsrc/StyledEdit.rsrc` for StyledEdit), not the ELF. `--member` is the TOC path of the thin executable (`usr/bin/StyledEdit`) and must satisfy the TOC path rules or the command returns `KPAC_ERR_USAGE`. The command prints `attr` lines on stdout and writes nothing else there. CMake appends that stdout to a copy of the configure-time metadata and passes the copy to `kpac create`. A duplicate `(member, attribute name)` between the handwritten lines and this stdout is `KPAC_ERR_META` at create time.

The reader is the little-endian subset of `ResourceFile::_ReadHeader`, `_ReadIndex`, `_ReadInfoTable`, `_ReadInfoTableEnd`, and `_ReadResourceInfo` (`src/kanso/kits/storage/ResourceFile.cpp` lines 796–1173) and the structs in `src/kanso/libs/include/kanso/storage/ResourcesDefs.h`. Integers are little-endian as stored. The byte-swapped magic is `KPAC_ERR_FORMAT`. This command does not swap endianness and does not enter the storage kit's swapped mode.

The file is an x86 resource file or a bare container. A file shorter than 4 bytes is `KPAC_ERR_FORMAT`. If the first four bytes are `52 53 00 00` (`kX86ResourceFileMagic`, `ResourcesDefs.h` lines 9–10), the container starts at file offset 4 (`kX86ResourcesOffset`). `_MakeEmptyResourceFile` writes those four bytes at file offset 0 and then calls `OffsetFile::SetTo(file, kX86ResourcesOffset)` (`ResourceFile.cpp` lines 1404–1413). `OffsetFile::ReadAt` and `WriteAt` add that base (`OffsetFile.cpp` lines 94 and 107). `_InitFile` takes the same branch (`ResourceFile.cpp` lines 424–428). Otherwise the container starts at file offset 0 and those first four bytes must be `00 10 4f 44`. Any other prefix is `KPAC_ERR_FORMAT`. This command does not open the ELF. The `.rsrc` file CMake passes is the file kanso-rc wrote, and that file begins with `RS\0\0`.

Every offset below is a container offset. The file offset is `base + container_offset`. A container shorter than 68 bytes is `KPAC_ERR_FORMAT`. A span whose container offset plus length is greater than `file_size - base` is `KPAC_ERR_FORMAT`.

Header, 68 bytes at container offset 0:

- u32 magic must be `0x444f1000` (on disk `00 10 4f 44`).
- u32 `resource_count`, at most 10000 (`kMaxResourceCount` in `ResourceFile.cpp` line 42).
- u32 index-section offset must be `0x44`.
- u32 admin-section size must equal `0x44 + align_up(132 + 12 * resource_count, 0x600)`, where `align_up(n, a) = ((n + a - 1) / a) * a`.
- 13 u32 pad bytes are ignored.

Index-section header, 132 bytes at container offset `0x44`:

- u32 at byte 0 of the header must be `0x44`.
- u32 at byte 4 must equal `align_up(132 + 12 * resource_count, 0x600)`.
- u32 at byte 12 must equal `0x44` plus that size.
- u32 at byte 16 must equal `0x168` (`kUnknownResourceSectionSize`).
- u32 at byte 120 is `info_table_offset`. u32 at byte 124 is `info_table_size`. Both are container offsets. Their span must lie inside the container.

Index entries start at container offset 200. Entry `i` (zero-based) is 12 bytes at `200 + 12 * i`: u32 data offset, u32 data size, u32 pad. The data offset is a container offset. The pad is ignored. This command reads exactly `resource_count` entries. It does not peek for the storage kit's unused-data end pattern. The info-table index field is 1-based and selects entry `index - 1`. A data span that runs outside the container is `KPAC_ERR_FORMAT`.

Info table: the span must lie inside the container, and `info_table_size` must be at least 8 or the command returns `KPAC_ERR_FORMAT` (`_ReadInfoTableEnd` rejects a shorter table, `ResourceFile.cpp` lines 1097–1098). The last 8 bytes are `resource_info_table_end`: little-endian `rite_check_sum`, then little-endian `rite_terminator` (`ResourcesDefs.h` lines 97–100). When `rite_terminator` is 0, `calculate_checksum` of the info-table bytes before those 8 bytes must equal `rite_check_sum`. That sum is the info-table prefix only. It does not cover the `RS\0\0` prefix, the resources header, the index, the resource data, or the end record. A mismatch is `KPAC_ERR_FORMAT`. A terminator other than 0 means there is no checksum, and that is not an error; those 8 bytes stay in the table and are parsed with the rest. The checksum is the unsigned sum of big-endian words, a short tail using only the remaining bytes with the first byte in the high position, which is `calculate_checksum` (`ResourceFile.cpp` lines 132–147 and 1108–1116). When the terminator is 0, the bytes before the end record are the type-code blocks. Each block is a u32 type code, then one or more infos, ended by an 8-byte separator whose two u32 values are both `0xffffffff`. Each info is: i32 id, i32 index, u16 `name_size`, then `name_size` bytes. An index outside `1..resource_count`, a repeated index, or a `name_size` that runs past the table is `KPAC_ERR_FORMAT`.

The attribute name is the name bytes without one trailing NUL when the last byte is NUL. When the last byte is not NUL, the name is all `name_size` bytes. An empty name is skipped. A name that contains a NUL is `KPAC_ERR_FORMAT`.

Emit one `attr` line only when that name equals one of `BEOS:APP_SIG`, `BEOS:ICON`, `BEOS:APP_FLAGS`, `BEOS:APP_VERSION`, `BEOS:MINI_ICON`, `BEOS:L:STD_ICON`, `BEOS:M:STD_ICON`. The type code is the block's type code. For every emitted name other than `BEOS:APP_SIG`, the value is the index entry's data bytes, unmodified, including a trailing NUL when the resource data has one. For `BEOS:APP_SIG` only, if the last data byte is `0x00`, drop that one byte before the value is hex-encoded. Those remaining bytes are what `kpac create` stores in the TOC. kanso-rc's lexer includes a NUL in every string (`src/kanso/tools/rc/lexer.l` lines 131–134, `addbuf('\0')` then `yylval.d.size = lexcnt`), and `app_signature` is one string (`parser.y` lines 1491–1503), so the dropped byte is that terminator. An embedded `0x00` that is not the last byte is kept in the TOC value. kanso-rc writes `BEOS:APP_SIG` with type `'MIMS'` and `BEOS:ICON` for a vector icon with type `'VICN'` (`parser.y` lines 1498–1503 and 1631–1635). Other resources are ignored and are not errors, including two ignored resources that share a name. Two emitted resources with the same name are `KPAC_ERR_FORMAT`. An emitted value longer than 1,048,576 bytes is `KPAC_ERR_FORMAT`. `kpac info` prints the stored TOC bytes and does not drop a NUL itself. A kept NUL is the `hex:` form. The stripped `BEOS:APP_SIG` is the MIME text.

### Stage walk

`kpac create --stage DIR` packs `DIR`. The walk is:

1. `lstat` every directory entry. Do not follow symlinks. A symlink becomes a symlink member. Its target string is `readlink` of that path, unchanged.
2. Skip the directory entries `.` and `..` only. A name such as `.keep` is a member when it passes the TOC path rules.
3. Reject anything that is not a directory, a regular file, or a symlink (FIFO, socket, device, or any other type) with `KPAC_ERR_FORMAT`.
4. `mode = st_mode & 0777`. If `st_mode` has `S_ISUID`, `S_ISGID`, or `S_ISVTX` set, return `KPAC_ERR_FORMAT`. Do not clear those bits and continue. Do not replace the mode.
5. If `st_dev` differs from `st_dev` of `DIR`, return `KPAC_ERR_FORMAT`. Do not cross a mount point.
6. Two hard links of one inode (`st_nlink > 1` on two paths) become two regular files. Each stores its own copy of the bytes. There is no link count in the TOC.
7. Apply the TOC path rules to every relative path. A forbidden name is `KPAC_ERR_FORMAT`, not a skip.
8. Emit TOC entries in lexicographic order of the relative path strings, compared as unsigned bytes (`strcmp` under `LC_ALL=C`). That order places a directory before a child whose path extends it with `/`.
9. Shared-prefix directories that exist in the stage are TOC directory entries. The writer does not drop them. Activation, not the writer, treats them as unowned. The writer does not invent a directory the stage does not contain. A file whose parent directory is missing from the stage is `KPAC_ERR_FORMAT`.

Non-empty regular files are zstd frames under the writer rule above. Empty regular files are stored. Directories and symlinks have no payload. Header `compression` is 1 when at least one frame was written and 0 when every entry is stored.

### Shared prefixes

These relative paths are the closed shared-prefix set. Membership is exact string equality. A longer path is not shared merely because it starts with one of these:

```
usr
usr/bin
usr/lib
usr/lib/kanso
usr/lib/kanso/add-ons
usr/lib/kanso/apps
usr/lib/kanso/bin
usr/lib/kanso/boot
usr/lib/kanso/non-packaged
usr/lib/kanso/non-packaged/add-ons
usr/lib/kanso/non-packaged/add-ons/Translators
usr/lib/kanso/non-packaged/add-ons/media
usr/lib/kanso/non-packaged/bin
usr/lib/kanso/non-packaged/lib
usr/lib/kanso/package-links
usr/lib/kanso/servers
usr/share
usr/share/kanso
usr/share/kanso/add-ons
usr/share/kanso/add-ons/Translators
usr/share/kanso/add-ons/media
usr/share/kanso/apps
usr/share/kanso/demos
usr/share/kanso/deskbar
usr/share/kanso/deskbar/menu
usr/share/kanso/develop
usr/share/kanso/develop/headers
usr/share/kanso/documentation
usr/share/kanso/fonts
usr/share/kanso/non-packaged
usr/share/kanso/non-packaged/develop
usr/share/kanso/non-packaged/develop/headers
usr/share/kanso/non-packaged/documentation
usr/share/kanso/non-packaged/fonts
usr/share/kanso/non-packaged/sounds
usr/share/kanso/packages
usr/share/kanso/preferences
usr/share/kanso/sounds
```

The set is every directory `find_directory` returns under `/usr` (`paths.cpp`), every ancestor of those directories that is still under `usr`, the module directory `usr/lib/kanso/apps` that `kanso_port_program` already uses, the Deskbar exception `usr/bin`, and `usr/share/kanso/demos`. `usr/lib/kanso/apps` is not a `find_directory` return. It is shared because two app modules must not own it. `usr/bin` is not a `find_directory` return either. `B_SYSTEM_BIN_DIRECTORY` remains `/usr/lib/kanso/bin`.

A TOC directory whose path is in this set is not a package-owned row. Activation calls `FileTree_ResolveMkdir` on `'/' + path`. It does not insert `package_files`. If the directory already exists, its `files.permissions` are left as they are. If `ResolveMkdir` created it, the column default 420 (`0644`) stays. The package mode is not applied. Extract `--dest` still creates that directory and chmods it to the TOC mode, because extract is a filesystem copy, not an ownership claim.

A TOC directory that is not in the set is owned. Files and symlinks are always owned. Owned-node rules are in the activation section. `file_count` counts owned nodes only: owned directories, regular files, and symlinks. It does not count attributes and it does not count shared prefixes.

The StyledEdit stage produces these 11 TOC entries. The three marked owned are the only `package_files` rows:

| TOC path | Kind | Owned |
|---|---|---|
| `usr` | dir | no |
| `usr/bin` | dir | no |
| `usr/bin/StyledEdit` | file | yes |
| `usr/lib` | dir | no |
| `usr/lib/kanso` | dir | no |
| `usr/lib/kanso/apps` | dir | no |
| `usr/lib/kanso/apps/StyledEdit.so` | file | yes |
| `usr/share` | dir | no |
| `usr/share/kanso` | dir | no |
| `usr/share/kanso/apps` | dir | no |
| `usr/share/kanso/apps/StyledEdit` | symlink | yes |

`file_count` for that package is 3. Uninstalling it deletes those three nodes and does not delete `usr/bin`. Another package's file in `usr/bin` remains.

### CMake

New file `cmake/KansoPackage.cmake`, included from the top `CMakeLists.txt` immediately after `include(cmake/KansoApps.cmake)`. It does not change `kanso_port_program` or `kanso_finish_ported_apps`. The root `CMakeLists.txt` is configured both as `build/` (Unix Makefiles) and as `build-guest/` (Ninja, cross). `kanso-rc` is already special-cased (`CMakeLists.txt` lines 223–228, `KANSO_RC`) so a guest build does not run a guest binary on the host. The pack command follows that rule. `src/kanso/tools/CMakeLists.txt` `kanso_tool()` builds one `${name}.cpp` and links `kanso_hw`. It is not the `kpac` target. `libkpac` and the `kpac` executable are still compiled for the target, so a guest image can inspect a package. They are not executed during a cross build.

`kanso_package` parses these arguments and no others:

```cmake
kanso_package(
  NAME <name>
  VERSION <version>
  SUMMARY <summary>
  [ARCHITECTURE <arch>]          # default x86_64; the only accepted value is x86_64
  PROVIDES <item>...
  REQUIRES <item>...
  [CONFLICTS <item>...]
  [REPLACES <item>...]
  [SUPPLEMENTS <item>...])
```

`PROVIDES`, `REQUIRES`, `CONFLICTS`, `REPLACES`, and `SUPPLEMENTS` are CMake lists. An empty item is omitted and does not emit a record. At least one `PROVIDES` item must equal the exact string `<NAME> = <VERSION>` with one space on each side of `=`. `REQUIRES` must include the exact string `kanso_base >= 2026.4`. If it does not, configuration fails. The function does not insert that requirement itself. `NAME` must not be `system` or `kanso_base`.

At configure time the function runs `file(WRITE)` on `${CMAKE_BINARY_DIR}/kpac/<name>-<version>-<arch>.kpacmeta`. That write is not `file(GENERATE)`. It runs when `kanso_package` is called, which is configure time, and it writes the `name`, `version`, `architecture`, `summary`, and resolvable lines only. `kanso_applet`, called later in the same `CMakeLists.txt`, runs `file(APPEND)` on that same file and adds one `applet` line. Neither call writes `attr` lines. Those are appended at build time to a copy.

```cmake
kanso_package_file(
  PACKAGE <name>
  TARGET <cmake target>
  KIND RUNTIME|LIBRARY
  DESTINATION <relative TOC directory>)
```

`RUNTIME` installs the thin executable:

```cmake
install(TARGETS <target> RUNTIME DESTINATION <destination>
        COMPONENT kpac-<name>)
```

`LIBRARY` installs the module:

```cmake
install(TARGETS <target> LIBRARY DESTINATION <destination>
        COMPONENT kpac-<name>)
```

Any other `KIND` fails configuration. For StyledEdit, `RUNTIME` is target `kanso_bin_StyledEdit` and destination `usr/bin`. `LIBRARY` is target `StyledEdit` and destination `usr/lib/kanso/apps`. The module file name is `StyledEdit.so` because `kanso_port_program` sets `PREFIX ""` and `SUFFIX ".so"`.

```cmake
kanso_package_symlink(
  PACKAGE <name>
  LINK <relative TOC path>
  TARGET <link text>)
```

This expands to `install(CODE)` that returns immediately unless `CMAKE_INSTALL_COMPONENT` equals `kpac-<name>`, then calls `file(CREATE_LINK)` with the link text and `"$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/<LINK>"` and `SYMBOLIC`. It uses `CMAKE_INSTALL_PREFIX`, which `cmake --install --prefix` sets to the stage. It does not invoke `ln`. It does not run at configure time. It does not touch the host `/`.

```cmake
kanso_applet(
  PACKAGE <name>
  SECTION <one of the four section names>
  MENU_NAME <single token, no TAB, no newline>
  EXEC <absolute path>)
```

Any other section fails configuration. The function runs `file(APPEND)` at configure time and adds one TAB-separated `applet` line to the metadata base `kanso_package` already wrote. `EXEC` for the current layout is `/usr/bin/<OUTPUT_NAME>`.

```cmake
kanso_package_build(
  PACKAGE <name>
  [STAGE <directory>]
  [DEPENDS <target>...]
  [RSRC <rsrc file>]
  [RSRC_MEMBER <relative TOC path>])
```

`RSRC` and `RSRC_MEMBER` are both set or both omitted. Setting one fails configuration. The custom target is `kpac-<name>`, with `EXCLUDE_FROM_ALL`. Nothing in the app's normal build depends on it. The output file is `${CMAKE_BINARY_DIR}/kpac/<name>-<version>-<arch>.kpac`. The default stage is `${CMAKE_BINARY_DIR}/kpac-stage/<name>-<version>`.

The pack commands are added only when `NOT CMAKE_CROSSCOMPILING` or when `-DKANSO_KPAC=` points at a host binary. When the build is cross-compiling and `KANSO_KPAC` is unset, the target's command is `cmake -E true` and the guest app build does not fail. The binary that runs is `$<TARGET_FILE:kpac>` in a native build, or `${KANSO_KPAC}` when that cache variable is set.

When the pack commands run, in order:

1. If `STAGE` was not passed: `cmake -E rm -rf -- <stage>`, then `cmake -E make_directory <stage>`, then `cmake --install <CMAKE_BINARY_DIR> --component kpac-<name> --prefix <stage>`.
2. If `STAGE` was passed: do not remove that directory and do not run `cmake --install`. The caller filled it. `DEPENDS` guarantees it exists before create runs.
3. Copy the configure-time metadata to `${CMAKE_BINARY_DIR}/kpac/<name>-<version>-<arch>.kpacmeta.build`.
4. If `RSRC` is set, run `kpac rsrc-attrs --rsrc <RSRC> --member <RSRC_MEMBER>` and append stdout to that copy.
5. Run `kpac create --stage <stage> --meta <copy> --output <kpac>`.

CMake never writes container bytes. The target depends on every `TARGET` passed to `kanso_package_file` for this package, on the extra `DEPENDS`, and on the `kpac` target when the host binary is the one just built.

`install()` destinations are relative TOC paths: `usr/bin` for the executable (the Deskbar and image path, not `B_SYSTEM_BIN_DIRECTORY`), `usr/lib/kanso/apps` for the module, and `usr/share/kanso/apps` for the symlink. They are not Haiku package-relative paths (`apps/StyledEdit` with no `usr`).

#### Worked example

Append to `src/kanso/apps/stylededit/CMakeLists.txt` in the CMake PR, after the existing `kanso_port_program` call:

```cmake
kanso_package(
    NAME stylededit
    VERSION 1.0.0
    SUMMARY "StyledEdit"
    PROVIDES "stylededit = 1.0.0"
    REQUIRES "kanso_base >= 2026.4")
kanso_package_file(PACKAGE stylededit TARGET kanso_bin_StyledEdit
                   KIND RUNTIME DESTINATION usr/bin)
kanso_package_file(PACKAGE stylededit TARGET StyledEdit
                   KIND LIBRARY DESTINATION usr/lib/kanso/apps)
kanso_package_symlink(PACKAGE stylededit
                      LINK usr/share/kanso/apps/StyledEdit
                      TARGET ../../../bin/StyledEdit)
kanso_applet(PACKAGE stylededit
             SECTION "Applications"
             MENU_NAME "StyledEdit"
             EXEC /usr/bin/StyledEdit)
kanso_package_build(PACKAGE stylededit
                    RSRC "${CMAKE_BINARY_DIR}/rsrc/StyledEdit.rsrc"
                    RSRC_MEMBER usr/bin/StyledEdit)
```

`RSRC` is the file `objcopy` puts in `.kanso.rsrc`. The pack step does not read xattrs and does not open the ELF. The app keeps running from the image (`/usr/bin/StyledEdit` staged by `scripts/kanso-stage.sh`) until a later image change replaces that copy. Building the `.kpac` does not change that. The package does not insert an `applications` row for `('Applications', 'StyledEdit')`, because that pair is in `applications.tab`.

A shared library a package actually ships (not the case for StyledEdit) is two members: the regular file `usr/lib/kanso/libfoo.so.1` and a symlink member `usr/lib/kanso/libfoo.so` whose target is `libfoo.so.1`. The format allows it. v1's StyledEdit package does not, because `libbe.so`, `libkanso.so`, `libtracker.so`, and `libtranslation.so` stay in the image. Replicants keep using the image `libbe.so`. That is decision 13 of the lock list, not a KPac limitation. `usr/lib/kanso` is a shared prefix. `usr/lib/kanso/libfoo.so.1` is an owned file. A private directory such as `usr/share/kanso/data` is not in the shared-prefix set, so the package that emits it owns that directory.

#### Escape hatch

Non-CMake upstream (Make, Meson, a prebuilt tree) fills the same stage shape and then the same CLI runs. The container does not record which build system ran.

```cmake
set(foo_stage "${CMAKE_BINARY_DIR}/kpac-stage/foo-1.2.0")
add_custom_target(foo_stage
    COMMAND make -C "${CMAKE_SOURCE_DIR}/third_party/foo"
            DESTDIR=${foo_stage} install
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${foo_stage}/usr/share/kanso/apps"
    )
kanso_package(NAME foo VERSION 1.2.0 SUMMARY "Foo"
              PROVIDES "foo = 1.2.0"
              REQUIRES "kanso_base >= 2026.4")
kanso_applet(PACKAGE foo SECTION "Applications"
             MENU_NAME "Foo" EXEC /usr/bin/foo)
kanso_package_build(PACKAGE foo STAGE "${foo_stage}"
                    DEPENDS foo_stage)
```

`STAGE` skips `cmake --install` and does not delete the caller's directory. The caller guarantees the stage exists before `kpac create` runs (`DEPENDS`). Symlinks inside that stage are still `file(CREATE_LINK)` or the foreign build's own install, and they stay inside the stage. No recipe language is introduced. Existing `.recipe` files under `/home/bob/Kanso-Ports` stay upstream text. A port ships with a `CMakeLists.txt` only when that port is actually shipped. Recipe file names and `haiku-*` category directories stay.

### CLI and library

Library: `libkpac`, a static library, sources in `src/kanso/libs/libkpac/`, public header `src/kanso/libs/libkpac/include/kpac.h`, its own `CMakeLists.txt`, added with `add_subdirectory` from the root `CMakeLists.txt` next to `libkanso`. It links `libzstd` and `libcrypto` (SHA-256 via `EVP_Digest*`). It does not link `libbe`, libsolv, `kanso_hw`, or libpq. The CLI is `src/kanso/tools/kpac/main.cpp` with its own `CMakeLists.txt`, added with `add_subdirectory` from `src/kanso/tools/CMakeLists.txt`. The target name is `kpac`, the output name is `kpac`, and it links `libkpac`, `libzstd`, and `libcrypto`. It parses argv and calls the library. No shell script. Activation lives in a separate static library `libkpac_vfs` (`src/kanso/libs/libkpac/vfs/`) that links `libkpac` and libpq. The `kpac` executable does not link it, so `kpac create` does not link libpq.

The exit status is this enum and no other:

```c
enum kpac_status {
    KPAC_OK = 0,
    KPAC_ERR_USAGE = 1,
    KPAC_ERR_IO = 2,
    KPAC_ERR_FORMAT = 3,
    KPAC_ERR_CHECKSUM = 4,
    KPAC_ERR_NOT_FOUND = 5,
    KPAC_ERR_META = 6
};
```

| Condition | Status |
|---|---|
| Success | `KPAC_OK` (0) |
| Bad argv, `--member` together with `--dest`, `--member` naming a directory, `rsrc-attrs` missing a flag | `KPAC_ERR_USAGE` (1) |
| Short read, missing path, short write, `--output` parent missing, `--dest` missing or not a directory, filesystem rejecting an xattr, blob write error, SQL error, connection is `app_user` | `KPAC_ERR_IO` (2) |
| Bad magic, version other than 1, `header_size` other than 176, unknown flag bit, limit exceeded, TOC or section grammar, path rules, kind or op or section or algorithm or `sig_version` outside its closed set, header `net` other than 0 or 1, reserved field non-zero, flag/offset contradiction, zstd frame shape (trailing byte, second frame, missing content size, missing checksum bit, window log above 23, decompressed length other than `raw_size`), duplicate attribute name, identity does not match a self-provides row, provides or replaces of `kanso_base`, identity name `system` or `kanso_base` | `KPAC_ERR_FORMAT` (3) |
| Header SHA-256 mismatch, body SHA-256 mismatch, per-file SHA-256 mismatch, zstd content-checksum failure | `KPAC_ERR_CHECKSUM` (4) |
| `extract --member` path is not a member; a C index is out of range | `KPAC_ERR_NOT_FOUND` (5) |
| Metadata grammar, a `net` line that is not `yes` or `no`, a second `net` line, missing self-provides line, missing `kanso_base >= 2026.4` requirement, duplicate `(path, attr)` in the metadata, package already activated, another package owns the directory, an applet exec path that is already a regular file, a `sandboxes` id that already belongs to another package, `kpac sign` on an archive that already has a signature | `KPAC_ERR_META` (6) |

Both of the following are stable. A later GUI links the C API. It does not parse `--human`, and it does not have to parse TAB records if it uses the iterators. The TAB records are the out-of-process contract for anything that runs the CLI.

```c
typedef struct kpac kpac;

typedef struct kpac_identity {
    const char *name;
    const char *version;
    const char *architecture;
    const char *summary;
} kpac_identity;

typedef struct kpac_member {
    const char *path;          /* relative TOC path */
    uint8_t kind;              /* 1 dir, 2 file, 3 symlink */
    uint32_t mode;             /* low 9 bits */
    uint64_t raw_size;
    const uint8_t *sha256;     /* 32 bytes; NULL for a directory or a symlink */
    const char *link_target;   /* NULL unless kind is symlink */
    uint32_t attr_count;
} kpac_member;

typedef struct kpac_attr {
    const char *name;
    uint32_t type_code;
    const uint8_t *value;
    uint32_t value_len;
} kpac_attr;

typedef struct kpac_resolvable {
    uint8_t kind;              /* 1..5 as in the TOC section */
    uint8_t op;                /* 1..6 */
    const char *name;
    const char *version;
} kpac_resolvable;

typedef struct kpac_applet {
    const char *section;
    const char *menu_name;
    const char *exec_path;
} kpac_applet;

typedef struct kpac_activate_opts {
    const char *scope;         /* NULL or "system"; anything else is KPAC_ERR_USAGE */
    const char *blob_dir;      /* NULL means "/data/blobs" */
    const char *kpac_path;     /* NULL means the text path in Names and versions.
                                  Stored as text. Not a files node. */
} kpac_activate_opts;

kpac_status kpac_create(const char *stage_dir, const char *meta_path,
                        const char *output_path);
kpac_status kpac_open(const char *path, kpac **out);
void        kpac_close(kpac *pkg);
kpac_status kpac_verify(kpac *pkg);
kpac_status kpac_extract(kpac *pkg, const char *member_path,
                        const char *output_path);
kpac_status kpac_extract_tree(kpac *pkg, const char *dest_dir);
const kpac_identity *kpac_get_identity(const kpac *pkg);
uint32_t    kpac_member_count(const kpac *pkg);
kpac_status kpac_member_at(const kpac *pkg, uint32_t index, kpac_member *out);
kpac_status kpac_member_attr_at(const kpac *pkg, uint32_t member_index,
                               uint32_t attr_index, kpac_attr *out);
uint32_t    kpac_resolvable_count(const kpac *pkg);
kpac_status kpac_resolvable_at(const kpac *pkg, uint32_t index,
                              kpac_resolvable *out);
uint32_t    kpac_applet_count(const kpac *pkg);
kpac_status kpac_applet_at(const kpac *pkg, uint32_t index, kpac_applet *out);
```

Indexes are zero-based and are the TOC, resolvable, and applet order. There is no hidden cursor. An index outside `0 .. count-1` returns `KPAC_ERR_NOT_FOUND` and does not write `*out`. Every pointer in a returned struct is valid until `kpac_close` on that handle and is not valid after it. `kpac_get_identity` returns NULL only when `pkg` is NULL. `trust` is not a field of `kpac_activate_opts`. The signature flag decides `packages.trust`: `unsigned` when the flag is clear, `present` when it is set. Neither value means the signature was checked.

`kpac_activate` and `kpac_deactivate` are declared in `src/kanso/libs/libkpac/include/kpac_vfs.h`, not in `kpac.h`:

```c
kpac_status kpac_activate(PGconn *conn, const kpac *pkg,
                          const kpac_activate_opts *opts);
kpac_status kpac_deactivate(PGconn *conn, const char *package_name,
                            const char *blob_dir);
```

`blob_dir` NULL in `kpac_deactivate` means `/data/blobs`.

Commands, all unprivileged. v1 has no `kpac activate` subcommand.

| Argv | stdout | stderr |
|---|---|---|
| `kpac create --stage DIR --meta FILE --output FILE` | empty on success | errors |
| `kpac rsrc-attrs --rsrc FILE --member REL` | `attr` lines only | errors |
| `kpac info FILE` | the record sequence below | errors |
| `kpac info --human FILE` | prose, not a grammar, not parsed | errors |
| `kpac list FILE` | member lines only, TOC order | errors |
| `kpac list --human FILE` | prose, not a grammar, not parsed | errors |
| `kpac extract --member REL --output FILE ARCHIVE` | empty | errors |
| `kpac extract --dest DIR ARCHIVE` | empty | errors |
| `kpac verify ARCHIVE` | exactly one checksum line | signature warning, not a failure |
| `kpac sign --key FILE ARCHIVE` | empty on success | errors |

`--human` writes a short paragraph per section to stdout. No test, script, or GUI parses it. The stable text is the TAB records.

`info` prints, in this order, and does not decompress and does not recompute hashes. The SHA-256 column is the stored `payload_sha256`, printed as hex. Summary is one field because it cannot contain a TAB.

1. `kpac\t<format_version>\t<name>\t<version>\t<architecture>\t<summary>\n` from the identity section. `<format_version>` is `1`, or `2` when the archive has a fetched member.
2. `net\tyes\n` when header `net` is 0, or `net\tno\n` when it is 1.
3. One line per resolvable, in file order: `provides|requires|conflicts|replaces|supplements \t <name> \t <op symbol> \t <version> \n`. The op symbol is `=`, `>=`, `>`, `<=`, `<`, or `!=`.
4. One member line per TOC entry. A directory or a regular file is `member \t dir|file \t <exactly 4 octal digits> \t <raw_size decimal> \t <64 lowercase hex> \t <path> \n`. A directory's hex is 64 zero digits. A symlink is `member \t symlink \t <4 octal digits> \t 0 \t - \t <path> \t <target> \n`. The digest column of a symlink is one hyphen, not hex. A fetched member is `member \t fetch \t <4 octal digits> \t <declared size> \t <64 lowercase hex> \t <path> \t <https URL> \n`. `kpac list` prints that line too. After `kind`, version 2 also prints `cli \t <command> \t <exec path> \t <state folder>`, then `cpu \t x86-64-v2` or `cpu \t x86-64-v3` when the level is not 0, then one `env \t NAME=VALUE` line per stored environment line.
5. Then attribute lines, members in TOC order, attributes in record order: `attr \t <path> \t <name> \t <8 lowercase hex digits of the type code> \t <value> \n`. `info` prints the stored TOC bytes. It does not drop a trailing NUL. When the value is valid UTF-8 and contains no TAB, no newline, and no NUL, `<value>` is those bytes. Otherwise `<value>` is `hex:` plus even-length lowercase hex. A `BEOS:APP_SIG` whose one trailing NUL `rsrc-attrs` already dropped prints as text. A value that still contains a NUL prints as `hex:`. An empty value is an empty field.
6. Then applet lines: `applet \t <section> \t <menu name> \t <exec path> \n`.
7. Then `signature \t absent \n` or `signature \t present \n`.

`info` does not print a checksum line. `list` prints only the member lines from step 4.

An illustration, not a golden file. `<raw-decimal>` and `<64-lowercase-hex>` are not the historical sizes 18312 and 197704, and they are not the current binary sizes. The mode column is four octal digits of that member's `mode`, not a required `0755`.

```
kpac	1	stylededit	1.0.0	x86_64	StyledEdit
net	yes
provides	stylededit	=	1.0.0
requires	kanso_base	>=	2026.4
member	dir	0755	0	0000000000000000000000000000000000000000000000000000000000000000	usr
member	file	0755	<raw-decimal>	<64-lowercase-hex>	usr/bin/StyledEdit
member	symlink	0777	0	-	usr/share/kanso/apps/StyledEdit	../../../bin/StyledEdit
attr	usr/bin/StyledEdit	BEOS:APP_SIG	4d494d53	application/x-vnd.Kanso-StyledEdit
applet	Applications	StyledEdit	/usr/bin/StyledEdit
signature	absent
```

`verify` writes exactly one stdout line:

| Condition | Line | Exit |
|---|---|---|
| Header digest, body digest, and every per-file digest match, and every zstd frame checksum matches | `checksum\tok\n` | 0 |
| Header digest mismatch | `checksum\tfail\theader\theader\n` | 4 |
| Body digest mismatch | `checksum\tfail\tbody\tbody\n` | 4 |
| A frame's content checksum fails | `checksum\tfail\tzstd\t<relative path>\n` | 4 |
| Uncompressed SHA-256 mismatches | `checksum\tfail\tmember\t<relative path>\n` | 4 |

Checks run in that order and stop at the first failure. Frame-shape errors are `KPAC_ERR_FORMAT` (exit 3) and write no stdout record; the stderr line is `kpac: ...`. I/O errors are exit 2 and write no stdout record. The signature warning, when the flag is known, goes to stderr and does not change the exit status. The two warning strings are the ones listed in the signature section.

`extract` rejects `--member` together with `--dest` with `KPAC_ERR_USAGE`. It verifies the header digest, the body digest, and the digest of every member it writes before writing. A checksum failure writes nothing and returns `KPAC_ERR_CHECKSUM`.

- `--member` on a regular file: write the uncompressed bytes to `--output` with `O_CREAT|O_TRUNC|O_WRONLY`, replacing an existing regular file, then `fchmod` to `mode & 0777`. Do not write attributes. If the parent of `--output` does not exist, return `KPAC_ERR_IO` and do not create it.
- `--member` on a symlink: if `--output` exists, `unlink` it, then `symlink()` with the stored target text. Do not follow the new link. Do not write the target as a text file. A missing parent is `KPAC_ERR_IO`.
- `--member` on a directory: `KPAC_ERR_USAGE`.
- `--member` that names no TOC path: `KPAC_ERR_NOT_FOUND`.
- `--dest DIR`: `DIR` must already exist and be a directory. If it does not, or it is not a directory, return `KPAC_ERR_IO`. Recreate the tree at `DIR + "/" + relative TOC path`, in TOC order, so parents come before children. `mkdir` each directory and `chmod` it to its mode, including shared-prefix directories. Replace a file that already exists. For a symlink member, `unlink` an existing node at that path, then `symlink()` with the stored target, unchanged. Do not follow a symlink out of `DIR`. Implement the walk with a directory file descriptor on `DIR` and `O_NOFOLLOW` on each component. If a component is a symlink, return `KPAC_ERR_IO` and stop. Attributes are written only on this path, as the Linux xattr `user.kanso.<name>` whose value is the u32le type code followed by the raw value bytes. That is the prefix `AppList_Attr` strips. If the filesystem rejects the xattr, return `KPAC_ERR_IO` and do not skip the attribute. Bytes already written under `DIR` stay.

### Path from a GUI

The stable interface is the C API above and the TAB records of `kpac info` and `kpac list`. A later Kanso window links `libkpac` in-process and calls `kpac_member_at` and the other index functions. KansoDepot is the existing candidate and is the wrong shape today: it includes the Haiku reader and it is not in `KANSO_TIER1_APPS` (`CMakeLists.txt` lines 136–137). No pull request in this stack adds a window, a menu, or a package-manager UI. Parsing `--human` is not the contract.

### Activation

```mermaid
sequenceDiagram
  participant CLI as kpac_activate
  participant PG as PostgreSQL
  participant Blob as /data/blobs
  CLI->>CLI: verify checksums
  CLI->>PG: read activated_at (no blobs yet)
  CLI->>Blob: write {uuid}.blob.partial
  CLI->>Blob: rename to {uuid}.blob
  CLI->>PG: BEGIN once
  Note over PG: not FileTree_ActivatePackage
  CLI->>PG: manifest, owned nodes, attributes
  CLI->>PG: COMMIT
  alt any step failed
    CLI->>PG: ROLLBACK if BEGIN ran
    CLI->>Blob: unlink blobs this attempt created
  end
```

Who writes rows: `kpac_activate` in `libkpac_vfs`. The connection must be the bootstrap owner or `ailang_system_role`. `app_user` can write some `files` rows and cannot upsert `packages`, `package_manifest`, or `applications`. If `current_user` is `app_user`, the function returns `KPAC_ERR_IO` and writes nothing. The CLI and the CMake pack step do not link this library. The privileged helper, a later PR, is what calls it on a running system. The activation PR adds the function and a test. It does not install a setuid helper and it does not run against a live guest.

The function does not call `FileTree_ActivatePackage`, `FileTree_BeginTransaction`, `FileTree_DeactivatePackage`, `FileTree_Delete`, `UUID_Create`, or `UUID_Delete`. `FileTree_ActivatePackage` always issues `BEGIN` and `COMMIT`. Nesting it inside the activation transaction would commit the outer transaction early. Those existing functions stay in the tree for `TestPackageActivation.ailang`. The new AILANG entry point is `FileTree_InsertOwned` in `src/kanso/vfs/FileTree.ailang`. It inserts one node and does not issue `BEGIN` or `COMMIT`. `kpac_activate` may call it or may run the same SQL through libpq. Either way there is one `BEGIN`, and it belongs to the caller of `FileTree_InsertOwned`.

`VFS_Schema_ActivateOne` (`Schema.ailang` line 499) today calls `FileTree_ActivatePackage`. The activation PR changes it to one `BEGIN`, one `FileTree_InsertOwned` per node, attribute writes, and one `COMMIT`. `VFS_Schema_ActivatePending` groups manifest rows by path: one node, then `FileTree_SetAttr` for every non-empty `attr_name`. Attribute length comes from the `BYTEA`, not from `StringLength` (the current code at lines 541–543). A NUL inside an icon must not truncate it. After `kpac_activate` commits, `activated_at` is non-zero, so `ActivatePending` does not do the work again.

#### Transaction

1. Run the same checks as `kpac verify`. A format error returns `KPAC_ERR_FORMAT`. A checksum error returns `KPAC_ERR_CHECKSUM`. No blob is written.
2. `SELECT activated_at FROM packages WHERE name = $1`. If the row exists and `activated_at` is not 0, return `KPAC_ERR_META`. The caller runs `kpac_deactivate` first. This function does not deactivate inside the transaction.
3. If any applet exec path `lstat`s as a regular file, return `KPAC_ERR_META`. If a `sandboxes` row already exists whose `id` is the package name and whose `package` is not this package, return `KPAC_ERR_META`. Neither case writes a row or a blob. Image binaries stay the image binaries.
4. For each regular file, generate a UUID in the `UUID_Create` form: 36 lowercase hex characters, version nibble `4`, variant nibble `8`, `9`, `a`, or `b`, groups `8-4-4-4-12`. Write the uncompressed bytes to `{blob_dir}/{uuid}.blob.partial` mode `0600`, then `rename` to `{blob_dir}/{uuid}.blob`. Remember the uuid. This happens before `BEGIN`. Do not call `UUID_Create`, which writes the final path in place.
5. `BEGIN` once.
6. Lock the package row (`SELECT ... FOR UPDATE`) or insert it. Re-check `activated_at`. Upsert `display_name` (the summary), `version`, `architecture`, `summary`, `kpac_path`, `trust`, `scope`, `has_binary`, `net`, and `binary_path`. `net` is the header value, 0 or 1. `binary_path` is the applet exec path (`/usr/bin/<Name>` when that is the path). Do not change `installed_by`. Do not set `installed`, `file_count`, or `activated_at` yet. `has_binary` is true when any owned regular file has an execute bit. A new row uses `installed_by = 'admin'`. A seed row keeps `installed_by = 'system'`.
7. Insert a `sandboxes` row when this package has an applet: `id` and `package` are the package name, `root_path` is `/data/sandboxes/` plus that id, `kind` is `quarantine`. That is the row `Init_PrepareSandboxes` already knows how to list. Both launch profiles use it. The profile itself is `packages.net`, not a new `kind`. Do not update a row whose `package` is a different name; step 3 already refused that id.
8. Delete that package's existing `package_manifest`, `package_resolvables`, and `applets` rows, then insert the new ones. `package_manifest.path` is `'/'` plus the TOC path. The TOC itself stays relative. The node row has `attr_name = ''` and carries `kind` (`dir`, `file`, or `symlink`), `mode`, `link_target`, `raw_size`, and `blob_sha256` (64 lowercase hex, or empty for a directory or a symlink). Further rows with the same path and a non-empty `attr_name` are attributes. An attribute row stores the same `kind` as its node row. `mode`, `link_target`, `raw_size`, and `blob_sha256` on that row are not set, so they stay the column defaults (493, `''`, 0, `''`). The node row is the one that carries the real mode, link target, size, and digest. `attr_type_code` and `attr_value` on the node row are 0 and empty. `seq` orders creation: TOC order, node row then its attributes. Applet `path` is the absolute exec path already stored in the applet record. `package_files.file_path` is the same absolute path as the manifest.
9. Walk the TOC. Shared-prefix directories: `FileTree_ResolveMkdir` on the absolute path. No `package_files` row. No `UPDATE` of `permissions`.
10. Owned directory: the parent already exists because TOC order handled it. If the child name does not exist, `INSERT INTO files (parent_id, name, type, permissions, owner_role) VALUES (..., 'dir', $mode, ...)` and insert `package_files`. If the child exists, is a directory, and no `package_files` row references that `file_id`, `UPDATE files SET permissions = $mode` and insert `package_files`. If any `package_files` row references it, or the existing node is not a directory, fail with `KPAC_ERR_META`. That return still runs the failure rule below: `ROLLBACK`, then unlink the blobs this attempt created, then return.
11. Regular file: if the child name exists, fail the same way. Otherwise one `INSERT` sets `type = 'file'`, `blob_uuid`, `blob_size = raw_size`, and `permissions = mode` together. There is no post-commit `UPDATE` and no window where the row is visible without its blob. Insert `package_files`. Insert `file_attributes` from the TOC. Refuse to commit a regular file whose `blob_uuid` is null or whose blob is shorter than `raw_size`.
12. Symlink: the same existence rule. `INSERT INTO files (parent_id, name, type, link_target, permissions, owner_role) VALUES (..., 'symlink', $target, $mode, ...)`. Do not call `FileTree_CreateLink` (`FT_CheckAccess` is the wrong check here). Insert `package_files`. No blob.
13. Insert `applets` on `(package, name)`.
14. Read `applications.tab` from `KANSO_APPLIST` or, if unset, `/usr/share/kanso/deskbar/applications.tab`. Parse three TAB fields the way `AppList_Load` does. For each applet, when `(section, name)` is absent from that file and absent from `applications`, insert one row. `section` is the applet section. `name` is the menu name. `path` is the absolute exec path (`path` is `NOT NULL` and has no default, `Schema.ailang` line 284). `origin` is the package name. Do not `UPDATE` an existing row. Never write `origin = 'system'`. `signature` is the stored TOC bytes of a `BEOS:APP_SIG` attribute on that applet's executable member, copied only when those bytes are UTF-8 and contain no NUL. `rsrc-attrs` already dropped one trailing NUL from that attribute, so a kanso-rc signature copies. An embedded NUL that was not the last resource byte stays in the TOC, `kpac info` prints it as `hex:`, and this step does not copy it; the column stays `''`. `icon` is the `BEOS:ICON` value when that attribute is present, and otherwise the default empty `bytea`. StyledEdit's `(Applications, StyledEdit)` pair is in the tab, so this step inserts nothing for it.
15. `UPDATE packages SET installed = true, file_count = <owned node count>, activated_at = <FT_UnixTime() seconds> WHERE name = $1`. `file_count` is owned directories plus files plus symlinks. For the worked example it is 3. It is not `toc_count` and it is not the attribute count.
16. `COMMIT`.
17. After commit, rewrite `/run/kanso/sandboxes.tab` with the same query `Init_PrepareSandboxes` uses. A failure of that write returns `KPAC_ERR_IO`. The rows stay. The next boot rewrites the tab from them.

On any failure after step 4: if step 5 ran, `ROLLBACK`, then `kpac_activate` unlinks every `{uuid}.blob` this attempt created, and it does that before it returns. The caller does not unlink those files. The PR 4 test asserts that they are absent on return. Do not unlink a blob that already existed. A crash between rename and commit can leave an unreferenced blob. v1 does not build a garbage collector. A later janitor can delete blobs whose names are not in `files.blob_uuid`. It is not in this stack.

Do not send the payload through `FileTreeServe` `CREATE` or `WRITE`. Those return `ERR` above 1 MiB. ShowImage's module is already larger than that cap. The format cap is 256 MiB.

#### Deactivate

`kpac_deactivate` does not call `FileTree_DeactivatePackage` or `FileTree_Delete`. `FileTree_Delete` unlinks the blob before `COMMIT`, so a rollback would restore the row and lose the bytes.

1. `BEGIN`.
2. `SELECT` the `blob_uuid` values of this package's file rows. Remember them.
3. Delete owned file rows, longest absolute path first. Before deleting a directory, if it still has a child whose `file_id` is not in this package's delete set, `ROLLBACK` and return `KPAC_ERR_META`. Do not call `UUID_Delete`. `ON DELETE CASCADE` clears `file_attributes`. Delete this package's `package_files`, `package_manifest`, `package_resolvables`, and `applets` rows. Delete `applications` rows whose `origin` is the package name. A row with `origin = system` stays. Delete the `sandboxes` row whose `id` is the package name and whose `package` is this package. Do not delete any other sandbox row.
4. `UPDATE packages SET installed = false, file_count = 0, activated_at = 0, kpac_path = NULL, trust = 'unsigned', binary_path = '', net = 0`. Do not delete the `packages` row.
5. `COMMIT`.
6. After commit, rewrite `/run/kanso/sandboxes.tab` the same way activation does, then unlink a remembered blob only when no remaining `files.blob_uuid` references it. If the commit fails, leave the blob files and leave the tab. Nothing under ext4 `/usr` is removed.

Shared prefixes are not in the delete set. Uninstalling StyledEdit does not remove `usr` or `usr/bin`. A second package's file there remains. The next boot's seed sees `kpac_path IS NULL` and may refresh `binary_path`, `display_name`, and `has_binary` from the seed. While the package is activated, `kpac_path` is not null and the seed writes nothing.

#### Column replacement for `hpkg_path`

`hpkg_path` stays in databases that already have it, because `ADD COLUMN IF NOT EXISTS` has already been applied by every boot, and nothing reads it. New code does not write it. Bootstrap gains:

```sql
ALTER TABLE packages ADD COLUMN IF NOT EXISTS kpac_path TEXT;
ALTER TABLE packages ADD COLUMN IF NOT EXISTS architecture TEXT;
ALTER TABLE packages ADD COLUMN IF NOT EXISTS summary TEXT;
ALTER TABLE packages ADD COLUMN IF NOT EXISTS trust TEXT NOT NULL DEFAULT 'unsigned';
ALTER TABLE packages ADD COLUMN IF NOT EXISTS scope TEXT NOT NULL DEFAULT 'system';
ALTER TABLE packages ADD COLUMN IF NOT EXISTS net SMALLINT NOT NULL DEFAULT 0;
UPDATE packages SET kpac_path = hpkg_path
  WHERE kpac_path IS NULL AND hpkg_path IS NOT NULL;
```

`kpac_path` holds text only. The archive is not extracted under that path and its bytes are not a blob.

#### Manifest rows

The activation PR replaces the `CREATE TABLE` in `src/kanso/vfs/Schema.ailang` (the statement at line 255, which Init opens through the symlink) with the final shape. A fresh database does not create the old table and then alter it.

```sql
CREATE TABLE IF NOT EXISTS package_manifest (
    package_name   TEXT NOT NULL REFERENCES packages(name) ON DELETE CASCADE,
    path           TEXT NOT NULL,
    kind           TEXT NOT NULL,
    attr_name      TEXT NOT NULL DEFAULT '',
    attr_type_code INTEGER NOT NULL DEFAULT 0,
    attr_value     BYTEA NOT NULL DEFAULT ''::bytea,
    seq            INTEGER NOT NULL DEFAULT 0,
    mode           INTEGER NOT NULL DEFAULT 493,
    link_target    TEXT NOT NULL DEFAULT '',
    raw_size       BIGINT NOT NULL DEFAULT 0,
    blob_sha256    TEXT NOT NULL DEFAULT '',
    PRIMARY KEY (package_name, path, attr_name)
);
```

`mode` default 493 is `0755`. That default is not applied over a shared prefix. Owned directories store the TOC mode on the node row (`attr_name = ''`). An attribute row stores the same `kind` as that node row and leaves `mode`, `link_target`, `raw_size`, and `blob_sha256` at these defaults.

A database that already booted still has the old table, because `CREATE TABLE IF NOT EXISTS` does not change it. After the new `CREATE`, bootstrap runs one migration, and only when the primary key is still the two columns `(package_name, path)`:

```sql
SELECT a.attname
FROM pg_constraint c
JOIN unnest(c.conkey) WITH ORDINALITY AS k(attnum, ord) ON true
JOIN pg_attribute a
  ON a.attrelid = c.conrelid AND a.attnum = k.attnum
WHERE c.conname = 'package_manifest_pkey'
  AND c.conrelid = 'package_manifest'::regclass
ORDER BY k.ord;
```

If that list is already `(package_name, path, attr_name)`, skip. If it is `(package_name, path)`, run:

```sql
ALTER TABLE package_manifest ADD COLUMN IF NOT EXISTS mode INTEGER NOT NULL DEFAULT 493;
ALTER TABLE package_manifest ADD COLUMN IF NOT EXISTS link_target TEXT NOT NULL DEFAULT '';
ALTER TABLE package_manifest ADD COLUMN IF NOT EXISTS raw_size BIGINT NOT NULL DEFAULT 0;
ALTER TABLE package_manifest ADD COLUMN IF NOT EXISTS blob_sha256 TEXT NOT NULL DEFAULT '';
ALTER TABLE package_manifest DROP CONSTRAINT package_manifest_pkey;
ALTER TABLE package_manifest ALTER COLUMN attr_value TYPE BYTEA
  USING convert_to(attr_value, 'UTF8');
ALTER TABLE package_manifest ALTER COLUMN attr_value SET DEFAULT ''::bytea;
ALTER TABLE package_manifest ADD PRIMARY KEY (package_name, path, attr_name);
```

Development databases have no manifest rows, so the `ALTER TYPE` has nothing to convert but the empty-string default. Take a dump before this migration on any database that already has manifest rows.

#### Seed rows

Replace the `ON CONFLICT` clause of each seed upsert (`iceweasel`, `stylededit`, `mailhound`, `jailprobe`) with an update that fires only while no KPac is installed:

```sql
ON CONFLICT (name) DO UPDATE SET
    binary_path = EXCLUDED.binary_path,
    display_name = EXCLUDED.display_name,
    has_binary = EXCLUDED.has_binary
WHERE packages.kpac_path IS NULL
```

StyledEdit's `EXCLUDED.binary_path` is still `''` and `EXCLUDED.has_binary` is still false. Those values apply only when `kpac_path` is null. When it is not null, the statement changes no column: not `binary_path`, not `has_binary`, not `display_name`, not `version`, not `architecture`, not `summary`, not `trust`, not `scope`, not `activated_at`. The rows are not deleted. There is no flag day.

#### Resolvables table

Added by the resolvable PR, in the same bootstrap, as this statement rather than a later patch on a different shape:

```sql
CREATE TABLE IF NOT EXISTS package_resolvables (
    package_name TEXT NOT NULL REFERENCES packages(name) ON DELETE CASCADE,
    scope        TEXT NOT NULL DEFAULT 'system',
    kind         TEXT NOT NULL,
    name         TEXT NOT NULL,
    op           TEXT NOT NULL,
    version      TEXT NOT NULL,
    PRIMARY KEY (package_name, scope, kind, name, op, version)
);
```

`kind` is `provides`, `requires`, `conflicts`, `replaces`, or `supplements`. `op` is `=`, `>=`, `>`, `<=`, `<`, or `!=`. `scope` is `system` in v1. There is no `symbol_version` column. PKG-002 proposed one for glibc symbol versions; v1 does not need it, because apps require `kanso_base` and not a symbol.

The same PR enables row security on this table and on `applets`. Applets are world-writable by omission today. That changes.

```sql
ALTER TABLE package_resolvables ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS pkgres_read ON package_resolvables;
CREATE POLICY pkgres_read ON package_resolvables FOR SELECT TO app_user USING (true);
DROP POLICY IF EXISTS pkgres_system ON package_resolvables;
CREATE POLICY pkgres_system ON package_resolvables FOR ALL TO ailang_system_role USING (true);

ALTER TABLE applets ENABLE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS applets_read ON applets;
CREATE POLICY applets_read ON applets FOR SELECT TO app_user USING (true);
DROP POLICY IF EXISTS applets_system ON applets;
CREATE POLICY applets_system ON applets FOR ALL TO ailang_system_role USING (true);
```

`kpac_activate` writes one resolvable row per record in the same transaction as the manifest. The resolvable PR can land as part of that function. It does not link libsolv. It does not read `solv/repo_haiku.h`.

The image provider is not inserted in v1. The later solver PR runs, once:

```sql
INSERT INTO packages (name, display_name, version, installed, installed_by, has_binary)
VALUES ('kanso_base', 'Kanso base', '2026.4', true, 'system', false)
ON CONFLICT (name) DO NOTHING;
INSERT INTO package_resolvables (package_name, scope, kind, name, op, version)
VALUES ('kanso_base', 'system', 'provides', 'kanso_base', '=', '2026.4')
ON CONFLICT DO NOTHING;
```

Until that row exists, the `requires` rows are data, not an enforcement. A KPac cannot create it: the name and a provides or replaces of `kanso_base` are rejected at create time, which is what keeps `ON CONFLICT DO NOTHING` from losing to a package that arrived first.

#### What "runnable" means in each PR

FileTree's FUSE mount, if it is built, is `/users` and `/shared` only (`FILETREE_KERNEL_VIEW.md` line 90). `execve("/usr/bin/StyledEdit")` opens the image file, not a `files` row. Publishing a VFS node at `/usr/bin/StyledEdit` does not hide the image binary and does not change Deskbar's launch of the system row.

- After the CMake PR, the `.kpac` exists and the image app runs as it does today.
- After the activation PR, a PostgreSQL test shows a `files` row, a non-null `blob_uuid`, `blob_size` equal to `raw_size`, the blob bytes matching the member SHA-256, a `symlink` row whose `link_target` is `../../../bin/StyledEdit`, an `applets` row whose `path` is `/usr/bin/StyledEdit`, a manifest path that begins with `/`, an unchanged mode on a pre-existing `usr/bin`, and a rolled-back second member that leaves no `package_files` row. On return from that failed `kpac_activate`, the blobs that attempt created are already absent and a blob that existed before the attempt is still there. The test asserts those facts. It does not unlink the files. That is a complete VFS program. It is not a guest boot, and it is not `execve` of the image path.
- The privileged helper (PR 7) is the one that runs activation on a running system. It is not in the blocking stack. v1's CLI stays unprivileged and does not grow an `activate` that writes `/data/blobs` as the calling user.

Home scope is a later PR with the same container. v1's `scope` column is always `system`. The helper for home scope is not designed here beyond the column being present so the later PR does not rename `kpac_path`.

#### Privileged helper (PR 7, not blocking)

One IPC. An abstract Unix socket in the style of `src/kanso/apps/installer/Installer.cpp`: `sun_path[0]` stays 0, and the name is copied to `sun_path + 1` (client lines 234–236, helper lines 674–676). The name is `kanso/kpac`, so the kernel address is `\0kanso/kpac`. It is not `kanso/install`. That name is already bound by the disk installer (`Installer.cpp` line 38) and its request line is `APPLY <device>\n` (line 247). Package activation does not multiplex onto it.

The peer check matches `Serve` lines 581–586: `SO_PEERCRED`, refuse when `uid != 0 && uid < 1000`. The helper process is `kpac-activate --helper` and must be root. It is not a unit of Init. `kanso-svc` starts it and restarts it (`restart_policy` `always`, `autostart` true, `enabled` true, `run_as` root, `depends_on` empty). The row name is `kpac_activate`. It is seeded beside `kanso_jaild` in `src/kanso/init/Schema.ailang`. `Svc_Launch` execs `binary_path` with no arguments, so the row's program is `/usr/lib/kanso/kpac-activate-helper`, which execs `/usr/bin/kpac-activate --helper`. The listener is still `\0kanso/kpac`. `scripts/kanso-stage.sh` installs both binaries and that script. `scripts/kanso-boot.sh` does not start the helper. The detached start in `a498d11` is removed when this row lands. The helper does not daemonize. It connects to PostgreSQL per request, so it may start before the database. Rejected alternatives are recorded under Alternatives and under Key Decisions.

The request is exactly two lines, and the password is not on the command line or in `argv`:

```text
ACTIVATE <username> <absolute-path>\n
PASS <password>\n
```

`username` matches `[A-Za-z0-9_]{1,32}`. The path is the rest of the first line, must start with `/`, and is the KPac file. The password is 1..128 bytes and contains no newline. The helper connects as the bootstrap role (`KANSO_PG_SUPER`, the role `Screen_Check` uses) and accepts the password only when this query returns a row:

```sql
SELECT 1 FROM users
WHERE username = $1
  AND is_admin = true
  AND password_hash = crypt($2, password_hash)
```

That is pgcrypto `crypt` against `users.password_hash`, the comparison `Screen.ailang` line 847 already runs, plus `is_admin`. The seed hash is `crypt('password', gen_salt('bf', 12))` (`Schema.ailang` lines 397–398). The helper does not call glibc `crypt` and does not read `/etc/shadow`. On success it calls `kpac_activate` with `blob_dir=/data/blobs` and `scope=system`, after the signature gate in the signature section. `kpac_activate` returns `KPAC_ERR_META` and writes no row and no blob when an applet exec path is already a regular file.

Every reply is one text line, then `\x1eSTATUS <n>\n`. The client distinguishes a helper failure from a `kpac_activate` failure by that text line, not only by `n`. `n` for a failed `kpac_activate` is that function's `kpac_status` (1 through 6). Helper-only failures use 7 through 10 so they do not collide with those values. A missing user and a wrong password are the same reply. The helper never writes the password to the log, to stderr, or into the reply.

| Outcome | Reply line | `n` |
|---|---|---|
| `kpac_activate` committed | `kpac-activate: ok` | 0 |
| `kpac_activate` returned `kpac_status` 1..6 | `kpac-activate: activate failed` | that `kpac_status` |
| Peer refused (`uid != 0 && uid < 1000`) | `kpac-activate: refused` | 7 |
| Malformed request | `kpac-activate: bad request` | 8 |
| Auth failure (the query returned no row) | `kpac-activate: auth failed` | 9 |
| Path missing, or not a regular file | `kpac-activate: no file` | 10 |
| Signature required and missing, or present and not verified | `kpac-activate: signature required` | 11 |

A request is malformed when it is not exactly two lines, the first line is not `ACTIVATE` plus a username matching `[A-Za-z0-9_]{1,32}` plus an absolute path, the second line is not `PASS` plus 1..128 bytes with no newline, or any further byte follows the password line. The helper checks the peer, then the request shape, then the query, then that the path is an existing regular file, then the signature gate, then `kpac_activate`. After `kpac_activate` returns, it appends one line to `/var/log/kanso/kpac.log`: time, username, package name, version, trust, and `commit` or `rollback`. A refused peer, a bad request, an auth failure, a missing file, and a signature refusal do not write that line.

`kanso-svc` starts this helper. The signature gate is the one in the signature section. `kpac_helper_have_key` still returns 0, so the running helper does not return status 11 yet. When the check is implemented, a missing public-key file leaves it off and activation still commits with `trust` of `unsigned` or `present`. A present file of 32 bytes turns it on. A clear flag and a failed check then return status 11 before `kpac_activate`. A signature that verifies sets `packages.trust` to `verified` after commit. Library activation still writes only `unsigned` or `present`.

### Observability

`kpac` writes errors to stderr, one line, prefixed `kpac:`. No syslog in the library. `verify` is the checksum report and its stdout is the one line specified above. `info` does not recompute checksums. Activation's record is the row: `packages.activated_at` (unix seconds, the unit `FT_UnixTime` writes at `FileTree.ailang` line 1887), `trust`, `kpac_path`, and `file_count` (owned nodes). The later helper appends the log line under `/var/log/kanso/` (`paths.cpp` line 42). v1 of the library does not create that file. There is no metrics endpoint and no alert. A failed checksum is an exit code, not a page.

### Security and privacy

Threats that are in scope for v1:

- A corrupt or hostile file claiming to be a KPac. Mitigation: magic, version, exact header size, unknown-flag rejection, hard limits before allocation, `header_sha256` over the header with both digests zeroed, `body_sha256` over every byte after the header until the signature or EOF, per-file SHA-256, zstd window log at most 23, and a decode buffer of exactly `raw_size`.
- A symlink that points outside the package. Mitigation: the lexical member check above. Activation stores the target string. It does not `symlink()` it onto the image filesystem.
- A setuid member. Mitigation: reject any mode bit outside `0777` at create time. Do not clear the bit and store the rest.
- A post-install script. Mitigation: the format has nowhere to put one, and the activator only inserts rows and blobs.
- An unsigned package where the public-key file is absent. Mitigation: a missing signature warns and records `trust = 'unsigned'`. A present signature is recorded as `present` and is not treated as verified. `kpac verify` does not check Ed25519.
- An unsigned or badly signed package on an image that contains the 32-byte public key, including the release image. Mitigation: the helper returns status 11 and does not activate. The admin password is a separate check. It answers who installs. The signature answers where the package came from. Installing the application is still not permission for it to access everything (`docs/plan/SANDBOX.md`). A signature is still not a privilege (`docs/plan/PACKAGES.md`).
- A package that publishes a name and no bytes. That is the current `FT_ActivateEntry` behavior. Severity high. The activation PR closes it: the `INSERT` sets `blob_uuid` and `blob_size`, and a regular file with a null uuid or a short blob does not commit.
- A package that deletes a directory another package still uses. Mitigation: shared prefixes are not `package_files` rows, and an owned directory that still has a foreign child rolls the uninstall back.
- Blob directory exposure. Production blobs stay mode `0600` under `/data/blobs`, which Init creates. The unprivileged CLI never writes there. `extract` writes into the directory the caller named.
- A helper that trusts `/etc/shadow`. The tree does not maintain that file. The helper uses the `users` row.

Out of scope: repository trust, minisign over an hpkr, sandbox policy for the new app, home-directory installs.

### Rollout

No feature flag. The version field is the gate. Order is the PR list. Until the activation PR merges, `kpac` is useful on its own: a developer can create, list, extract, and verify a StyledEdit package without a database. If the stack stalls there, the image apps still run and the archive is still inspectable. Rollback of the CMake PR is reverting the `kanso_package*` calls; the image build does not invoke them. Rollback of the schema PR leaves unused columns (`IF NOT EXISTS`, new primary key). Take a dump of `package_manifest` before the primary-key change on any database that already has rows. The seeded developer database has no manifest rows today.

Do not reconfigure CMake as a verification step. The host build directory is `build/`. It has `build/Makefile` and it does not have `build/build.ninja`. `build-guest/` is not the host build. Library tests compile with a direct `c++` invocation documented in the PR plan. Do not boot a guest. Do not rebuild the image. Do not stage the dirty print-kit, OpenGL, or netservices2 edits. Do not commit anything under `src/haiku-upstream`.

## API and interface changes

New, all in the PRs below:

- `kpac.h` and `libkpac` as above.
- `kpac_vfs.h` and `libkpac_vfs`, linking libpq, used by the test and later by the helper.
- `cmake/KansoPackage.cmake` and one include line in the root `CMakeLists.txt`.
- `ExpanderRules.cpp`: replace the `.hpkg` rule. The new rule is source-only until an image ships `kpac`.

```cpp
_AddRule("application/x-vnd.kanso-kpac", ".kpac", "kpac list --human %s",
    "kpac extract --dest %output_dir% %s");
```

The old `application/x-vnd.kanso-package` / `.hpkg` / `package list` rule is removed in that same edit so Expander does not advertise a tool the image does not contain. Until the image is rebuilt, the running Expander is unchanged. This document does not claim the running Expander can list a KPac.

`kanso_port_program`'s signature is unchanged. `find_directory` is unchanged. `paths.cpp` is unchanged.

## Data model changes

| Change | Where | When |
|---|---|---|
| `kpac_path`, `architecture`, `summary`, `trust`, `scope` on `packages`. `kpac_path` is text. The archive is not a blob. | `src/kanso/vfs/Schema.ailang` | Activation PR |
| `packages.net` (`SMALLINT NOT NULL DEFAULT 0`), set from header `net`. `packages.binary_path` set to the applet exec path. A `sandboxes` row whose id is the package name. Deactivate clears both columns and deletes that sandbox row and `applications` rows with that `origin`. | `src/kanso/vfs/Schema.ailang`, `libkpac_vfs` | Launch, after this design |
| `services` row `kpac_activate`, program `/usr/lib/kanso/kpac-activate-helper` | `src/kanso/init/Schema.ailang` | Launch, after this design |
| `hpkg_path` left in place, no new writer | same | Activation PR |
| `package_manifest` created in the final shape: key `(package_name, path, attr_name)`, `attr_value BYTEA`, plus `mode`, `link_target`, `raw_size`, `blob_sha256`. Guarded `ALTER` only when an existing key is still `(package_name, path)`. | same | Activation PR |
| `FileTree_InsertOwned` inserts a dir, file, or symlink and does not issue `BEGIN`/`COMMIT`. The file `INSERT` sets `blob_uuid`, `blob_size`, and `permissions`. | `src/kanso/vfs/FileTree.ailang` | Activation PR |
| `kpac_activate` does not call `FileTree_ActivatePackage`. One outer transaction. | `libkpac_vfs` | Activation PR |
| Deactivate selects uuids, deletes rows without `UUID_Delete`, unlinks after `COMMIT` | `libkpac_vfs` | Activation PR |
| Shared prefixes are `ResolveMkdir` only. Directory mode is updated only for an owned directory. | `libkpac_vfs` | Activation PR |
| Seed `ON CONFLICT` updates `binary_path`, `display_name`, and `has_binary` only `WHERE kpac_path IS NULL` | `Schema.ailang` | Activation PR |
| `package_resolvables` created. RLS on that table and on `applets`: `SELECT` for `app_user`, `ALL` for `ailang_system_role` | `Schema.ailang` | Resolvable PR |

`src/kanso/init/VFS_Schema.ailang` and `src/kanso/init/OS/FileTree.ailang` are symlinks. Edit the target once.

## Alternatives considered

### Keep hpkg and ignore packagefs

A small reader and writer could skip users, groups, scripts, and global-writable directories and still produce a file Haiku calls an hpkg. That was rejected, and it would still fail here.

- The on-disk metadata is a `.PackageInfo` attribute stream. The only parser in the tree is the Haiku package kit under `src/haiku-upstream`, which this plan does not port and which is not in the Kanso link.
- KansoDepot already includes `<package/hpkg/PackageReader.h>` and cannot build (`CMakeLists.txt` lines 136–137). Shipping hpkg keeps that dependency.
- `ExpanderRules.cpp` would keep calling `package list`, and `src/bin/package` is the Haiku tool, also unported.
- The layout hpkg authors assume (`apps/`, `bin/` relative to a packagefs root) is not what `find_directory` returns, and it is not `/usr/bin/<Name>`, which is the path Deskbar already launches.
- libsolv's Haiku glue includes `<solv/repo_haiku.h>` (`LibsolvSolver.cpp` line 20). Feeding it hpkg attributes pulls that fork back in. KPac's records are ordinary reldeps.

The cost of a new magic is a new extractor. The cost of hpkg is the kit, the parser, and the layout. The extractor is smaller.

### One squashfs or erofs image per app

`PORTS_DESIGN.md` lines 308–311 describe a built 6.6.18 config without `CONFIG_SQUASHFS` and without `CONFIG_EROFS_FS`. No fragment in `config/buildroot` turns either on. `linux-sandbox.fragment` does turn overlay and FUSE on, for the jail and for the FileTree view, not for packages. A per-app compressed image would need a kernel filesystem this tree does not select, a mount at the app path, and a second story for attributes and resolvables. Overlay of hundreds of lower directories is the stack `PORTS_DESIGN.md` already rejected (lines 317–318). KPac stays a file a userspace process can `pread`.

### A directory plus a JSON manifest

This is the stage directory plus the `.kpacmeta` file, without packing. It is what CMake produces a moment before `kpac create`. Shipping that pair loses a single file to copy, a header checksum, a body checksum, per-member checksums, a place for binary attributes that JSON handles badly, and one rename as the unit of "this package arrived". Activation would be "trust this directory", which is the failure mode PKG-002 was written to leave. The stage directory remains the build input. It is not the artifact.

### OCI, or tar with PAX headers

An OCI layout or a tar with PAX `SCHILY.xattr.*` headers can carry bytes and arbitrary string attributes. It does not carry a typed attribute `(name, uint32 type_code, raw value)` that maps onto `file_attributes` without another convention, and it does not carry provides and requires as records libsolv can ingest without a side file. PAX xattrs are also a poor fit for a type code plus a binary HVIF icon: every producer picks a different prefix. A tar of the stage would still need the metadata file beside it, which is the JSON alternative plus compression. KPac puts the identity, the TOC, the typed attributes, the resolvables, the applets, and the checksums in one file with fixed integer widths.

### Helper IPC and credentials that were not chosen

G40 lines 87–91 describe glibc `crypt` against `/etc/shadow`, and they leave the helper as either a unit of Init or a socket. Neither credential nor the Init unit is the design.

- `/etc/shadow` is not written by `Pw_Sync` and is not what `Screen_Check` compares. A helper that called glibc `crypt` on that file would not see the Kanso administrator password. The chosen check is the `users` row and pgcrypto `crypt`.
- A unit of Init would be a second scheduler and a second request encoding. The disk installer already shipped an abstract socket, a peer-uid check, one short request, and a `\x1eSTATUS` trailer (`Installer.cpp`). The package helper copies that style onto a new name, `\0kanso/kpac`.
- Reusing the name `kanso/install` would collide with `APPLY <device>`. The installer socket stays the disk installer.
- Starting the helper from `kanso-boot.sh` and detaching it does not restart it when it exits. `a498d11` does that. The service row does, because `kanso-svc` applies `restart_policy`.

## Why this layout

Per-file zstd uses a library the image already builds. SHA-256 uses OpenSSL, which `kanso.mk` already depends on. The TOC is explicit so `extract --member` is a seek. The identity section is in the file because the 176-byte header is the smallest header that also holds an identity offset, and the name does not fit in the old reserved bytes. The resolvable records are the libsolv reldep, not a Haiku document. The signature is a trailer with a flag, so an absent trailer is a normal v1 file. `body_sha256` covers the bytes that decide where activation writes.

## Risks

| Risk | Severity | Mitigation |
|---|---|---|
| Activation publishes a name and no bytes. `FT_ActivateEntry` inserts `files` and never sets `blob_uuid`. | High | The owned-file `INSERT` sets `blob_uuid`, `blob_size`, and `permissions` in one statement. The test reads the blob back. |
| `FileTree_ActivatePackage` issues `BEGIN`/`COMMIT`. Calling it inside the activation transaction commits early. | High | `kpac_activate` does not call it. `FileTree_InsertOwned` does not issue `BEGIN` or `COMMIT`. |
| Two packages both contain `usr/bin/<app>`. Deleting every parent `package_files` row removes `usr/bin` or refuses because the directory is not empty. | High | Shared prefixes are not owned. Uninstall deletes the owned nodes only. The PR 4 test installs a second package under `usr/bin` and uninstalls the first. |
| `paths.cpp` and PKG-002 disagree, and `/usr/bin` is not a `find_directory` return. | High if an implementer "corrects" the executable into `usr/lib/kanso/bin` | Member and applet paths for the executable are `/usr/bin/<OUTPUT_NAME>`. `paths.cpp` is not edited. Payload bytes are blobs. `kpac_path` is text. |
| `AppList_Insert` forces `origin = 'system'` on conflict (line 111). Line 138 does not protect a package row whose name is in the tab. | High for StyledEdit's menu row | Activation inserts `applications` only when `(section, name)` is absent from `applications.tab`. StyledEdit's system row stays. Package name `system` is rejected. |
| The stylededit seed rewrites `binary_path` and `has_binary` on every boot (line 409). | High once a KPac is installed | The `UPDATE` is guarded by `kpac_path IS NULL`. |
| Categories awk keeps one menu-name field (`kanso-deskbar-links.sh` lines 48–52). A space in `$3` is dropped. A fourth tab is written as a NUL inside field 3 (`AppList.ailang` lines 159–168). | Medium | KPac applet records use TAB in the metadata and explicit lengths in the binary. v1 CMake menu names are a single token. The package does not write `applications.tab`. |
| The stack stops after the CLI. Packages can be built and cannot be installed. | Medium | `kpac info`, `list`, `extract`, and `verify` are useful with no database. The image apps keep running. Activation is the next PR, not a rewrite of the CLI. |
| Dirty tree and the submodule. Print kit, OpenGL, and netservices2 are in the worktree and are unrelated. | Medium | PRs touch only the files they list. Nothing under `src/haiku-upstream`. |
| libsolv is not in the image and the only glue includes `repo_haiku.h`. | Medium | v1 writes rows and does not link the library. The later pool PR uses stock reldeps. Do not `dlopen` `libpackage-add-on-libsolv.so`. |
| `FileTreeServe` rejects blobs above 1 MiB. ShowImage's module is already 1,462,792 bytes in `build/` and 1,564,456 bytes in `build-guest/`. | High if activation uses the socket | Activation writes `{uuid}.blob` directly. The format cap is 256 MiB. |
| `package_manifest` primary key hides every attribute after the first, and `TEXT` corrupts icons. | High for icons | Fresh bootstrap creates the final key and `BYTEA`. The `ALTER` runs only when the old two-column key is still there. |
| zstd frame that expands past `raw_size`, or a window larger than 8 MiB. | Medium | Output buffer is exactly `raw_size`. Window log max is 23. A larger window or the wrong length is `KPAC_ERR_FORMAT`. SHA-256 is checked after decode. |
| Implementer treats FUSE or overlay, now enabled in `linux-sandbox.fragment`, as a reason to mount the package. | Medium | The container is userspace. FUSE in that fragment is the document view at `/users` and `/shared` (`FILETREE_KERNEL_VIEW.md` line 90). |
| A helper written to G40's shadow-file sentence never accepts the admin password. | High for PR 7 | PR 7 uses `users.password_hash` and pgcrypto `crypt`. It is not in the blocking stack. |

## Open questions

None. The identity section, the attribute input, the single activation transaction, shared-prefix ownership, the helper socket `\0kanso/kpac`, the pgcrypto check, and the signature requirement are decided above. The public key is `kanso-packages-2026`, the 32 raw bytes already in the image overlay. The private key is not generated here. Home scope and a GUI are later PRs with those contracts. They are not undecided alternatives. Launch profiles are `docs/plan/KPAC_LAUNCH.md`.

## Key Decisions

1. **KPac is a new container, not a thinner hpkg.** The Haiku kit, `.PackageInfo`, and packagefs paths are the problem, not only the mount. Magic is `KPAC`, version 1, header 176 bytes.
2. **The recipe is the app's `CMakeLists.txt`.** `kanso_package` and `kanso_package_build` stage and call `kpac create`. Kanso-Ports `.recipe` files are not converted.
3. **`libkpac` plus the `kpac` CLI is the tool.** CMake does not write bytes. A GUI, later, links the same C API. `scripts/kanso-install.sh` is not extended. `kanso_tool()` is not the `kpac` target.
4. **CMake runs only at package build time.** Install is `kpac_activate` reading the file. The target machine does not need CMake. The pack command runs on the host (`NOT CMAKE_CROSSCOMPILING` or `KANSO_KPAC`).
5. **Non-CMake builds are a pre-filled stage directory** passed as `STAGE` to `kanso_package_build`. The format does not record the build system.
6. **No packagefs, package_daemon, pkgman, or Haiku package-kit behaviors.** No users, groups, global-writable directories, or scripts. The submodule is not edited.
7. **libsolv is not linked in v1.** Rows are plain reldeps. `repo_haiku.h` is not a dependency. PR 6 selects stock libsolv and builds the pool from those rows. It does not set a Haiku disttype.
8. **Published executable paths follow the image and Deskbar, not a correction of `paths.cpp`.** `/usr/bin/<Name>` is what `kanso-deskbar-links.sh` line 70 writes. It is not a `find_directory` return. `B_SYSTEM_BIN_DIRECTORY` is `/usr/lib/kanso/bin` (lines 314–316). Do not move the executable there. `usr/share/kanso/apps` (lines 353–357) and `usr/share/kanso/packages` (lines 371–373) are `find_directory` paths. `usr/lib/kanso/apps` is the module directory the build already uses and is a shared prefix. PKG-002's `/var/kanso/packages/<system|home>/<name>/<version>/` is not adopted. `paths.cpp` is not edited. Member bytes are `/data/blobs/{uuid}.blob`. `kpac_path` is text and the archive is not a blob.
9. **The base image is one virtual provider, `kanso_base` version `2026.4`.** Apps require `kanso_base >= 2026.4`. Create rejects a package named `system` or `kanso_base`, and rejects a provides or replaces of `kanso_base`. glibc, kits, kernel, and Init are not KPacs. `origin = 'system'` stays Init's.
10. **v1 scope is system.** The `scope` column exists. Home scope is a later PR. The CLI does not need root. Activation on a running system is PR 7, not the activation-library PR. The connection role is the bootstrap owner or `ailang_system_role`.
11. **A missing signature warns in `kpac verify` and in library activation. An image that contains the public key requires a verified signature.** Decided 2026-12-15, key named 2026-12-16. The trailer is optional for the file format. Flag clear warns with `kpac: <file>: no signature; installing anyway` and `kpac verify` still succeeds. A present block warns `kpac: <file>: signature present, not enforced` from `kpac verify` and from library activation. Those two do not verify Ed25519. The key id is the 19 bytes `kanso-packages-2026`. The public key is the 32 raw bytes at `/usr/share/kanso/keys/kanso-packages-2026.pub`, already in the image overlay. The private key stays offline. `kpac sign` reads a passphrase-protected PKCS#8 PEM through libcrypto and does not run the `openssl` program. The helper verifies `[0, signature_offset)` with that public key. A missing file is status 11, the same as a file that is not 32 bytes, an unsigned package, a well-formed trailer with the wrong key id, or a bad signature. The only way to skip the check is CMake option `KPAC_TEST_UNSIGNED`, which the image build does not set. A corrupt trailer stays `KPAC_ERR_FORMAT`. A signature that verifies sets `packages.trust` to `verified`. The release image contains the file, so the check is on. The admin password answers who may install. The signature answers where the package came from. Installing an application is not permission to access everything (`docs/plan/SANDBOX.md`, `docs/plan/GROK_INSTALLERS.md`). A signature is not a privilege (`docs/plan/PACKAGES.md`).
12. **The file is readable without a mount.** Overlay and FUSE being enabled in `linux-sandbox.fragment` does not change that. Squashfs and erofs are not selected and are not used.
13. **Shared libraries and their soname symlinks are members.** Kits stay dynamic and in the image. `libbe.so` is not copied into the package. Symlinks are in the format now. `FileTree_InsertOwned` learns them in the activation PR. `FileTree_ActivatePackage` is not the entry point.
14. **Identity is a section, not a filename.** Header size is 176. `header_sha256` covers `[0, 176)` with both digests zeroed. `body_sha256` covers `[176, signature_offset)` or `[176, file_size)`. Header `compression` 0 means every entry is stored. Header `compression` 1 means at least one zstd frame, and empty files stay stored. Writers use level 3, a content checksum, a content size, and window log 23. Readers cap the window at 23 and do not require level 3. One public exit enum, `kpac_status`.
15. **Attributes have one input.** `kpac create` reads `attr` lines and does not call `getxattr` or open an ELF. `kpac rsrc-attrs` reads the `.rsrc` file (the bytes of `.kanso.rsrc`) and prints those lines. A file that begins `52 53 00 00` is a container at offset 4; otherwise the container is at offset 0 and must begin `00 10 4f 44`. The command drops one trailing NUL from `BEOS:APP_SIG` only. CMake appends the lines at build time. `kanso_package` is `file(WRITE)` at configure time. `kanso_applet` is `file(APPEND)` at configure time.
16. **Shared prefixes are not package-owned.** The closed list in this document is exact. `ResolveMkdir` creates a missing parent and leaves an existing one's mode alone. Directory mode is applied only to an owned directory. `file_count` is the owned-node count. StyledEdit is 11 TOC entries and 3 owned nodes.
17. **One activation transaction.** Blobs are renamed to `{uuid}.blob` before `BEGIN`. The `INSERT` sets `blob_uuid`, `blob_size`, and `permissions`. On failure, `kpac_activate` unlinks the blobs that attempt created after `ROLLBACK` and before it returns. Deactivate unlinks unreferenced blobs only after `COMMIT`. Manifest paths are absolute. Seed updates run only `WHERE kpac_path IS NULL`. An attribute row copies the node row's `kind` and leaves `mode`, `link_target`, `raw_size`, and `blob_sha256` at the column defaults. An `applications` insert sets `section`, `name`, `path`, and `origin`.
18. **StyledEdit is the first artifact** (`stylededit-1.0.0-x86_64.kpac`) and keeps running from the image. Seed rows are not deleted. Its Deskbar row stays `origin = 'system'` because the name is in `applications.tab`.
19. **The privileged helper is one abstract socket, `\0kanso/kpac`.** Peer check and the `\x1eSTATUS` trailer match `Installer.cpp`. The request is `ACTIVATE` then `PASS`. Authentication is `users.password_hash = crypt($2, password_hash)` with `is_admin`. A committed activate is `kpac-activate: ok` and `STATUS 0`. A failed `kpac_activate` is `kpac-activate: activate failed` and `STATUS` equal to that `kpac_status` (1–6). A refused peer is 7, a bad request is 8, auth failure is 9, a missing file is 10, and a signature refusal, when the public-key file has turned the check on, is 11. The client tells helper failures from `kpac_activate` failures by the reply line. The password is not logged. A unit of Init is not the design. `kanso-svc` is the process that starts the helper, and it restarts it. `kanso-boot.sh` does not. `/etc/shadow` and glibc `crypt` are not the design. The socket name `kanso/install` stays the disk installer. This PR is not in the blocking stack.
20. **Both the TAB records and the C index API are stable.** `--human` is not.

## PR Plan

Host tests do not reconfigure CMake, do not use `build-guest/`, and do not boot a guest. `build/build.ninja` is not in the tree. `build/Makefile` is. Library tests are a direct compile. Each PR merges on its own. Five PRs are the blocking stack. Four later entries are not.

### PR 1 — Land the KPac specification

- **Title:** docs: add the KPac v1 container specification
- **Files:** `docs/plan/KPAC.md` (this document, with the `/tmp` draft paths removed and the status left as Draft until the byte-level tests in PR 2 exist)
- **Depends on:** none
- **Description:** Add the specification next to `PACKAGES.md` and `PORTS_DESIGN.md`. Add a one-line pointer at the top of those two files and at the top of `docs/plan/lanes/G40-PKG-solver-vfs.md` saying the shipping container is KPac and that their hpkg and `/var/kanso/packages` layout text is historical. Do not delete the old documents in this PR. No code.

### PR 2 — `libkpac` and the `kpac` CLI

- **Title:** kpac: userspace reader, writer, and CLI
- **Files:** `src/kanso/libs/libkpac/CMakeLists.txt`, `src/kanso/libs/libkpac/**` (including `include/kpac.h` and `tests/kpac_tests.cpp`), `src/kanso/tools/kpac/CMakeLists.txt`, `src/kanso/tools/kpac/main.cpp`, `src/kanso/tools/CMakeLists.txt` (`add_subdirectory(kpac)` only; not `kanso_tool()`), the root `CMakeLists.txt` (`add_subdirectory` for `libkpac`), `src/kanso/apps/expander/ExpanderRules.cpp` (MIME and extension only)
- **Depends on:** PR 1
- **Description:** Implement the version-1 layout: create from a stage directory and a metadata file, `rsrc-attrs`, info, list, extract, verify. Link `libzstd` and `libcrypto`. The static library does not link libpq. Records on stdout as specified. No PostgreSQL, no VFS, no install. Update the Expander rule source to `application/x-vnd.kanso-kpac` and `.kpac`. Do not claim a running image's Expander can list a KPac. The pack-time cross guard is PR 3; this PR still compiles `libkpac` and `kpac` for the target.
- **Test:** one `main`, the test file plus the library sources. Do not compile `tools/kpac/main.cpp` into the test.

```text
c++ -std=c++17 -Wall -Wextra -I src/kanso/libs/libkpac/include \
  src/kanso/libs/libkpac/*.cpp src/kanso/libs/libkpac/tests/kpac_tests.cpp \
  -lzstd -lcrypto -o /tmp/kpac_tests
/tmp/kpac_tests
```

The test builds a stage with the StyledEdit TOC shape (the shared-prefix directories, one empty file, one small file, one in-archive symlink) and a metadata file whose identity is `stylededit` / `1.0.0` / `x86_64` / `StyledEdit`. It includes one `attr` line and does not set an xattr. It runs create, verify, info, list, and extract. Info's identity line matches the metadata after the file is renamed. The test also feeds a bad magic, a version of 2, a set unknown flag, a `..` path, a setuid mode, an escaping symlink, a reserved `u16` that is not zero, a zstd frame whose output would exceed `raw_size`, a zstd frame with a trailing byte, a bad header digest, and a bad body digest.

### PR 3 — CMake pack step for StyledEdit

- **Title:** cmake: pack StyledEdit as a KPac
- **Files:** `cmake/KansoPackage.cmake` (new), root `CMakeLists.txt` (one `include`), `src/kanso/apps/stylededit/CMakeLists.txt` (the `kanso_package*` calls)
- **Depends on:** PR 2
- **Description:** Add the functions from the CMake section, including `KIND`, the list arguments, `EXCLUDE_FROM_ALL` target `kpac-stylededit`, configure-time `file(WRITE)`, and `kpac rsrc-attrs` against `${CMAKE_BINARY_DIR}/rsrc/StyledEdit.rsrc`. Skip the pack command when cross-compiling unless `KANSO_KPAC` is set. This PR does not reconfigure, does not stage unrelated dirty files, and does not change how StyledEdit is linked or staged into the image. The artifact name is `stylededit-1.0.0-x86_64.kpac`. The image app keeps running from `/usr/bin/StyledEdit`.
- **Test:** the PR 2 unit test already packs a synthetic stage through the same CLI. This PR is reviewable as CMake only. A configure, when someone later chooses to run one, is `cmake --build build --target kpac-stylededit` against the existing Unix Makefiles, not a new Ninja tree and not `build-guest`.

### PR 4 — Manifest, blobs, and symlink activation

- **Title:** vfs: activate a KPac into blobs and file rows
- **Files:** `src/kanso/vfs/Schema.ailang`, `src/kanso/vfs/FileTree.ailang` (`FileTree_InsertOwned`; `VFS_Schema_ActivateOne` stops calling `FileTree_ActivatePackage`), `src/kanso/libs/libkpac/vfs/**`, `src/kanso/libs/libkpac/include/kpac_vfs.h`, `src/kanso/libs/libkpac/tests/kpac_activate_tests.cpp`
- **Depends on:** PR 2. Does not need PR 3's StyledEdit target; the test builds its archive with `kpac_create`.
- **Description:** Add `kpac_path` and the other package columns. Create `package_manifest` in the final shape, with the guarded `ALTER` for an old key. Add `FileTree_InsertOwned` with no `BEGIN`/`COMMIT`. Set `blob_uuid`, `blob_size`, and `permissions` in the file `INSERT`. Group attributes by absolute path. Shared prefixes use `ResolveMkdir` and do not become `package_files` rows. Apply directory mode only to owned directories. Keep one transaction inside `kpac_activate`. Deactivate selects uuids, deletes rows without `UUID_Delete`, and unlinks after commit. Change the seed `ON CONFLICT` to the `kpac_path IS NULL` guard. Do not drop seed rows. The launch rules, not this PR, set `binary_path` and `net` and refuse an exec path that is already a regular file. Do not insert an `applications` row over a tab row. Do not call `FileTree_ActivatePackage`. This PR does not run on a guest and does not install a privileged helper. The test vendors the SQL it applies, including RLS. It does not execute the AILANG bootstrap.
- **Test:** PostgreSQL is required only when `KANSO_TEST_PG` is set. The test skips (exit 0, a printed `SKIP`) when it is unset. When it is set, it is a libpq connection string. The test creates a temporary blob directory, applies the vendored SQL, activates a fixture, and asserts: the manifest path is absolute; blob bytes match; the symlink target is `../../../bin/StyledEdit`; a pre-existing shared `usr/bin` keeps its permissions; a second package that also has a file in `usr/bin` still has that file after the first package is deactivated. It then forces a failure on a later entry. On return from `kpac_activate` the test asserts that the `{uuid}.blob` files that attempt created are absent, that a blob which already existed is still there, and that no `package_files` row from the attempt remains. `kpac_activate` unlinked those files after `ROLLBACK` and before returning. The test does not unlink them. `UUID_Delete` does not run inside the transaction. Direct compile, same shape as PR 2, plus `-lpq`, and still one `main`.

### PR 5 — Resolvable rows

- **Title:** vfs: write KPac provides and requires into package_resolvables
- **Files:** `src/kanso/vfs/Schema.ailang` (the `CREATE TABLE` and the RLS policies for `package_resolvables` and `applets`), `src/kanso/libs/libkpac/vfs/activate.cpp` (the insert, same transaction)
- **Depends on:** PR 4
- **Description:** Create `package_resolvables` and insert one row per record. Enable the RLS policies in the activation section. No libsolv, no `repo_haiku.h`, no solver behavior. The fixture's `requires kanso_base >= 2026.4` and `provides stylededit = 1.0.0` round-trip. Deactivate deletes the rows. A provides of `kanso_base` never reaches this insert because create already rejected it.
- **Test:** same PostgreSQL gate as PR 4. Extend `kpac_activate_tests` rather than adding a guest test.

### Later — not in the blocking stack

These are specified so the contracts stay stable. They are not required to ship the format, the CLI, or the activation library.

#### PR 6 — libsolv pool from the rows

- **Title:** pkg: build a libsolv pool from package_resolvables
- **Files:** a new `src/kanso/libs/libkpac/solv/` that calls stock libsolv (`pool_str2id`, `pool_rel2id`, `repo_add_idarray`). Buildroot package selection for `libsolv` when this PR lands. Not `src/haiku-upstream/**`.
- **Depends on:** PR 5
- **Description:** Load `package_resolvables` into a pool. Insert the virtual `kanso_base = 2026.4` solvable from the SQL in the activation section. Report a missing requirement. Do not include `solv/repo_haiku.h`. Do not `dlopen` the Haiku add-on. Do not solve against Kanso-Ports.

#### PR 7 — System-scope activation on a running machine

- **Title:** kpac: root helper for system activation, as a kanso-svc service
- **Files:** `src/kanso/tools/kpac-activate/` (`--helper`), `src/kanso/tools/kpac/` (`kpac sign`), `scripts/kanso-stage.sh` (the helper wrapper), `scripts/kanso-boot.sh` (remove the detached start), `src/kanso/init/Schema.ailang` (one `services` row). Not `scripts/kanso-install.sh`. Not an Init unit. Not the `kanso/install` socket.
- **Depends on:** PR 4 (PR 5 if resolvables must be written in the same boot)
- **Description:** This is activation on a running system. It is not in the blocking stack. The image installs `/usr/bin/kpac` and `/usr/bin/kpac-activate`. `kanso-svc` runs `/usr/lib/kanso/kpac-activate-helper` as root and restarts it. That script execs `/usr/bin/kpac-activate --helper`. `kanso-boot.sh` does not start it. The helper listens on `\0kanso/kpac`, checks `SO_PEERCRED` the way `Installer.cpp` lines 581–586 do, reads `ACTIVATE` and `PASS`, accepts the password with the `users.password_hash` query in the helper section, then applies the signature gate, then calls `kpac_activate` with `/data/blobs`. Replies are the lines and status numbers in that section: `STATUS 0` after a commit, the `kpac_status` value on an activate failure, 7–10 for peer refusal, a bad request, auth failure, and a missing file, and `STATUS 11` with `kpac-activate: signature required` when the check is on and the signature is missing or does not verify. The key id is `kanso-packages-2026`. `kpac sign` is the signature section. The password is not logged. No PAM, polkit, D-Bus, sudo, glibc `crypt`, `/etc/shadow`, or the `openssl` program. It logs one line under `/var/log/kanso/` after `kpac_activate` returns. An exec path that is already a regular file is `KPAC_ERR_META` and writes nothing. The `activate` subcommand stays off the unprivileged CLI. `kpac verify` keeps the checksum warning.

#### PR 8 — Home scope

- **Title:** kpac: home-scope activation
- **Depends on:** PR 7
- **Description:** Not designed in this document beyond `packages.scope` and a separate blob namespace the helper will own. No work until system scope is in use.

#### PR 9 — GUI is not in this stack

- **Title:** none in this stack
- **Files:** none
- **Depends on:** PR 2's `libkpac`, the C index API, and the TAB records of `kpac info` and `kpac list`
- **Description:** A later KansoDepot change deletes the Haiku `<package/hpkg/PackageReader.h>` includes, links `libkpac`, and is added back to the tier-1 list only when it builds. No window, menu, or package-manager UI is part of PRs 1–5. The contract is `kpac_member_at` and the other index functions, plus the TAB records. Parsing `--human` is not the contract.

## References

- `src/kanso/libs/libkanso/image/paths.cpp` lines 36, 42, 68, 309–311, 314–316, 330–331, 335–337, 353–357, 366–373
- `src/kanso/vfs/Schema.ailang` (imported as `src/kanso/init/VFS_Schema.ailang`) lines 63–99, 201–285, 397–419, 477–574, 742–820
- `src/kanso/vfs/FileTree.ailang` (imported as `src/kanso/init/OS/FileTree.ailang`) lines 817–846, 947–961, 1107–1133, 1606–1626, 1771–1967
- `src/kanso/vfs/FileTreeEdit.ailang` lines 251–269 (`FileTree_CreateLink`)
- `src/kanso/vfs/UUIDStore.ailang` lines 49–59, 159–207, 215–305
- `src/kanso/init/FileTreeServe.ailang` lines 33–34, 445–456, 759, 818, 877, 1137, 1204
- `src/kanso/init/FileTreeKernel.ailang` lines 181–189
- `src/kanso/init/AppList.ailang` lines 53–80, 111, 122–182
- `src/kanso/init/Init.ailang` lines 1893–1894, 1995–1998
- `src/kanso/init/Screen.ailang` line 847
- `src/kanso/init/Passwd.ailang` lines 314–340
- `src/kanso/apps/installer/Installer.cpp` lines 38, 230–247, 581–588, 668–676, 699
- `scripts/kanso-deskbar-links.sh` lines 13–18, 45–70, 92–101
- `src/kanso/data/deskbar/categories` lines 1–24
- `cmake/KansoApps.cmake` lines 1–113, 204–275
- `cmake/KansoResources.cmake` lines 57, 81–88
- `CMakeLists.txt` lines 121–137, 187, 223–228
- `src/kanso/tools/CMakeLists.txt` (`kanso_tool`)
- `src/kanso/apps/stylededit/CMakeLists.txt` and `StyledEdit.rdef` lines 1–16
- `src/kanso/apps/expander/ExpanderRules.cpp` lines 74–75
- `src/kanso/libs/include/kanso/storage/ResourcesDefs.h`
- `src/kanso/kits/storage/ResourceFile.cpp` lines 42, 132–147, 796–1173
- `src/kanso/tools/rc/parser.y` lines 1489–1638
- `config/buildroot/package/kanso/kanso.mk` lines 63–64
- `config/buildroot/board/kanso/qemu-x86_64/linux-sandbox.fragment` lines 1–16
- `config/buildroot/board/kanso/qemu-x86_64/linux.fragment` lines 77–84
- `docs/plan/PORTS_DESIGN.md` lines 287–383
- `docs/plan/PACKAGES.md` lines 1–83, 212–247
- `docs/plan/lanes/G40-PKG-solver-vfs.md` lines 13–55, 87–91, 100–106
- `docs/plan/lanes/G34-PORTS-kansoports-hpkg-vfs.md` lines 15–23, 59–72
- `docs/plan/lanes/vfs/VFS-E-PACKAGE-ACTIVATION.md` lines 19–49, 75–82
- `docs/plan/FILETREE_KERNEL_VIEW.md` lines 1–4, 67–73, 90, 178–183
- `src/haiku-upstream/src/kits/package/solver/Solver.cpp` lines 30 and 35 (read only)
- `src/haiku-upstream/src/kits/package/solver/libsolv/LibsolvSolver.cpp` line 20 (read only)
- `src/kanso/apps/kansodepot/packagemanagement/OpenPackageProcess.cpp` lines 24–29 (Haiku reader; app not in the tier-1 build)
