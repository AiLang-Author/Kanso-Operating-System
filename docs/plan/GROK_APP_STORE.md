# Brief: Depot, the Kanso app store

## The goal

A native Kanso app, **Depot**, lists the packages hosted on kansoos.com,
installs, updates and removes them. Every install goes through
`kpac-activate`, which checks the administrator password and the package
signature (`kanso-packages-2026`). The store downloads and shows; it never
decides trust.

Signature `application/x-vnd.Kanso-Depot`, Deskbar section `Applications`,
menu name `Depot`, binary `/usr/bin/Depot`. Ships in the image.

The user-visible name may change to "App Store" later. Keep it in one
place: the rdef's app name and one string constant the window title and
messages use. The signature and binary name stay `Depot`.

## Prerequisites

- `kpac sign` and the signature check in `kpac-activate` (status 11),
  gate 6 of `KPAC.md`. Depot is built against a helper that refuses
  unsigned packages.
- `KPAC_LAUNCH.md` revised and reviewed, so an installed app can start.
  Depot can be built before launch works; "Open" stays disabled until then.

## The server (kansoos.com, built by Gemini)

Read-only HTTPS. `os_version` and `arch` are query parameters.

| Request | Returns |
|---|---|
| `GET /api/depot/v1/check?os_version=V&arch=x86_64` | release status, `latest_os`, `catalog_etag` |
| `GET /api/depot/v1/packages?os_version=V&arch=x86_64[&category=C][&q=Q]` | `{count, catalog_etag, packages:[...]}`, honours `If-None-Match` (304) |
| `GET /api/depot/v1/packages/{name}?os_version=V&arch=x86_64` | one package |
| `GET /depot/files/{os_version}/{arch}/{filename}` | the `.kpac` bytes |

A package object: `name`, `version`, `os_version`, `arch`, `category`,
`summary`, `description`, `filename`, `size_bytes`, `sha256`, `depends`,
`signature`, `download_url` (a path; prefix `https://kansoos.com`),
`updated_at`.

**What Depot trusts from this JSON: nothing that matters.** Name,
summary, category and description are display text. `sha256` is checked
against the download, which catches a broken transfer and nothing more.
Whether the package installs is decided by `kpac-activate` from the
signature inside the file. `depends` is display only; v1 packages need
only `kanso_base` (see "Dependencies").

`V`, the OS version, comes from `/etc/os-release` `VERSION_ID` in the
image. It must be the same string as the depot's release row and its
directory. Decided 2026-12-16: `2026.4`, the `kanso_base` version every
KPac already requires. The image sets `VERSION_ID=2026.4`.

## The work, in order

### 1. Helper requests Depot needs

`kpac-activate` today takes `user`, `password` and a **path**, and root
opens that path. Change the install request to carry the package as an
**open file descriptor** (`SCM_RIGHTS`) instead of a path:

- Depot runs jailed (it uses the network). A file it downloaded is in its
  own private directory, a path root should not have to resolve.
- Root opening a caller's path is a confused deputy. An fd means the
  helper reads exactly what the caller could read, nothing else.

Requests, text lines plus the fd where noted. Every request is checked
with `SO_PEERCRED` as today.

- `INSTALL <user>` + password line + the `.kpac` fd. Reply `STATUS n`.
- `REMOVE <user> <name>` + password line. Calls `kpac_deactivate`.
- `LIST`. No password. One line per installed package:
  `<name>\t<version>\t<trust>\t<installed_by>`. Read-only, from the
  `packages` table the helper already has open. Depot does not open
  Postgres (libkanso and apps never do).

Status lines Depot shows (map them in one table):
0 installed, 9 wrong password or not an administrator, 10 not a file,
11 not signed by the Kanso key, `KPAC_ERR_CHECKSUM` damaged download,
`KPAC_ERR_FORMAT` not a Kanso package. Anything else: "Install failed
(status n)" plus the helper's line.

### 2. Depot, the app

One window, Kanso interface kit, no web view.

- **Left:** categories from the catalog, plus "Installed" and "Updates".
- **Middle:** `BColumnListView` with name, version, size, and a state
  column (Install / Installed / Update).
- **Right:** the selected package: name, version, summary, description,
  size, and two lines from the package itself once downloaded: "Uses the
  network" (the package's `net` capability, `KPAC_LAUNCH.md`) and
  "Signed by Kanso" or the helper's refusal. One button: Install,
  Update, Remove or Open.
- **Search** field filters the loaded catalog locally; `q=` is not needed
  for v1.
- **Password:** Install and Remove ask for the administrator name and
  password in a modal panel, send them to the helper, and drop them from
  memory right after (`explicit_bzero`). Not stored, not cached.
- **Progress:** download bytes over `size_bytes`, then "Installing...".
- **Offline:** a cached catalog (`ETag` + JSON under the app's settings
  directory) is shown with a "Last updated" line; install needs the
  network.

HTTP: libcurl from the image (`BR2_PACKAGE_LIBCURL`), TLS through its
OpenSSL, the system CA bundle, `CURLOPT_PROTOCOLS_STR "https"`, redirects
only to https on kansoos.com, a size cap of `size_bytes`. The download
goes to a temp file in Depot's private directory, `sha256` is checked,
then the fd goes to the helper and the file is deleted.

### 3. Updates

"Updates" lists installed packages whose catalog version is newer. Compare
with libsolv's `pool_evrcmp_str` (libsolv is already in the image for
`pkg`), not a string compare. Update is Install of the newer file; the
helper replaces the rows in one transaction.

### 4. Jail

Depot is a catalog entry with the `net` profile: network, its own
private directory, no access to the user's documents. It reaches the
helper only through `\0kanso/kpac`. Add the sandbox row and check
`/proc/<Depot pid>/root` has no `/users`.

### Dependencies

v1 packages require only `kanso_base` and ship any other library they
need (`KPAC_LAUNCH.md`, `/pkg`). `kpac-activate` refuses a package whose
`requires` names anything else, so a user never installs half an app.
Solving with libsolv against the catalog is a later PR.

## Publishing (the user's machine, not the image)

`App-Store-Scripts-Tools-Packager/kpac-publish.sh <kpac>... --host <ssh target> --category <name>`:

1. `kpac sign --key ~/kanso-keys/kanso-packages-2026.key` on each file.
   The key is a passphrase-protected PKCS#8 PEM, read through libcrypto.
   The passphrase is not an argument. The key id written is
   `kanso-packages-2026`. There is no `--key-id` switch.
2. `kpac verify --key <pub>` checks the Ed25519 trailer against that raw
   32-byte public key and prints `signed by kanso-packages-2026: ok`,
   then checks checksums. `<pub>` is an argument. The default in the
   script is the raw key in the image overlay. The helper still refuses
   an unsigned or badly signed package (status 11).
3. Write `<file>.kpac.json` (category, summary, description) from the
   package's own identity section and a `--category` argument.
4. `rsync` the files to `<host>:/opt/kansovcs/static/depot/<V>/x86_64/`,
   then run the depot indexer there.

The host is an argument. No server address, user or token goes in the
repository. The private key path is an argument with that default and is
never copied.

## Rules

- One function per operation, files around 2000 lines, comments that
  state what is true. No shelling out to curl or openssl.
- Depot never runs as root, never opens Postgres, never writes under
  `/usr`, never passes `--insecure` options to curl.
- Commit as Ailang-author (bob@pop-os.lan), no co-author trailer, stage
  named files only, don't push. Claude reviews step 1 before step 2.

## Test

- On the QEMU guest with a local copy of the depot (or kansoos.com once
  packages are up): the catalog lists, search filters, Install of a signed
  package asks for the password and the app appears in Deskbar.
- An unsigned package and a package with one flipped byte are refused
  with the right message, and nothing is written to `/data/blobs`.
- Wrong password: refused, nothing written.
- Remove takes the app out of Deskbar; Updates shows a newer version after
  the depot gets one.
- Pull the network: the cached catalog still shows, Install says offline.
