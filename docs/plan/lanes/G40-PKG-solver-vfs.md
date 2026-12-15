# Grok 40: packages on the VFS — dependency solving, install scope, trust (lane PKGSOLVE)

The shipping container for first-class native apps is KPac, specified in `docs/plan/KPAC.md`. The hpkg format and the `/var/kanso/packages` layout in this document are historical.

Lane: `PKGSOLVE`. Task IDs: PKG-100 and up.
**Builds on**: the VFS branch `vfs` (Phase 1 chunk E `packages` /
`package_files`, Phase 2 roles J, RLS K, capabilities L, visibility N), and
G34 Part B (the package kit and the `package` tool ported to Kanso). Read
`docs/plan/PORTS_DESIGN.md` (sections 3 and 5, "Recommended combination")
and `docs/plan/lanes/vfs/VFS-PLAN.md` first.
Work in `~/kanso-wt/PKGSOLVE` on branch `lane/PKGSOLVE` from `vfs` (not from
main: the VFS tables live there until Phase 2 is merged). Commit to
`lane/PKGSOLVE` only; push nothing. The real PC is off limits (COMMON.md 4b).

## The user's decisions (binding, 2026-12-10)

1. **hpkg stays.** Package files, `PROVIDES` / `REQUIRES` / `CONFLICTS` /
   `REPLACES` / `SUPPLEMENTS`, versions and compatible versions are Kanso's.
2. **Installed state lives only in the VFS.** No parallel file-based
   record (no `/boot/system/packages` listing, no package_daemon state).
   Package payloads are stored so that **Phase 3 encryption can move them
   later without touching package records**: every installed file is a
   `files` row reached through the UUID blob store (`UUIDStore`), or a path
   alias resolved through one function, never a hard-coded path in the
   package tables.
3. **The base system is one virtual provider, versioned per release.**
   Kanso releases on a fixed cadence (quarterly, or twice a year; the
   cadence is a setting, the scheme is not). Everything in a release is
   versioned together. The ports tree is aligned to releases. Flatten
   dependencies as far as possible.
4. **Install scope is the capabilities model.** The installing user chooses
   in a window: **for me** (their private location) or **for everyone**
   (the system location, which needs the administrator). Admin elevation
   is offered to every user (they still have to authenticate). Same model
   as private and shared folders.
5. **Trust both ways.** Verify minisign signatures on repositories and
   packages. **Unsigned packages are allowed, with a warning.** Per-user
   installs keep the damage of a bad package to one user.

## What to build

### 1. The solver: libsolv, fed from the VFS

- Kanso resolves hpkg dependencies with libsolv
  (`src/haiku-upstream/src/kits/package/solver/`, the libsolv add-on).
  Buildroot has libsolv. Upstream libsolv has a Kanso mode (an hpkg/hpkr
  reader and Kanso's version comparison); **check first** whether it builds
  against Kanso's package kit, and say what is missing. Do not write a
  solver.
- **Installed repository = the VFS.** Kanso builds its "installed" set from
  the activated packages directory. Replace that one source with a query:
  a new table, filled at activation from each package's metadata:
  `package_resolvables(package_name, scope, kind, name, op, version,
  compat_version)`, `kind` in provides / requires / conflicts / replaces /
  supplements. SQL then answers "what provides X" and "what needs Y"
  without the solver.
- **Remote repositories** stay hpkr files, read with the ported package kit.

### 2. The base as one provider, per release

- The image's buildroot system is not a set of solvable packages. The image
  build generates one virtual package, **`kanso_base`**, with
  `version = <release>` (for example `2027.1` for the first quarterly
  release of 2027) and provides for what ports are allowed to need: the kit
  libraries (`lib:libbe`, ...), standard commands, data the image ships.
- A port built for release R requires `kanso_base >= R` and nothing finer
  from the base. Apps are static (PORTS decision 4), so that one edge is
  most of their dependencies. Security rebuilds within a release bump the
  package revision, not the release.
- **Ports alignment**: one branch or tag of the ports repository
  (`Kanso-Ports`) per release; a release's ports are built against that
  release's base and published as that release's repository. A user on
  release R sees release R's repository.
- Write down the release numbering, how a quarterly vs twice-yearly cadence
  changes nothing in the scheme, and what happens to packages from release
  R-1 after an upgrade to R (they keep working if `kanso_base >= R-1` is
  still true; the next sync replaces them).

### 3. Install scope: for me or for everyone

- Two install locations, both VFS-backed: **user** (private to the
  installing user, owned by their PG role, invisible to others through RLS
  and N's visibility rules) and **system** (visible to every user,
  writable only through the administrator).
- The **install window** (a Kanso app, the same look as the package
  installer in KansoDepot) shows what will be installed or removed (the
  solver's transaction), the trust state (below), and the choice **For me**
  / **For everyone**. "For everyone" asks for the administrator's password.
- **Admin elevation**: a small privileged installer helper (root, started
  per request, no long-running daemon) that performs system-scope
  transactions after the window authenticates the user against the Linux
  user database (glibc `crypt` against `/etc/shadow`; no PAM unless the
  image already has it; no polkit, D-Bus or sudo dependency). Report the
  design, the interface between the window and the helper, and how it is
  audited (a row per system transaction: who, what, when).
- The solver works per user: the installed set for a user is the system
  scope plus that user's scope. A user package may satisfy only that
  user's dependencies.
- Map onto L's capabilities: installing for me is a capability every user
  holds; installing for everyone is the admin capability.

### 4. Transactions

- One solver result = one VFS transaction: extract every package to a
  staging area, write all `packages` / `package_files` /
  `package_resolvables` rows in one `BEGIN` ... `COMMIT`, then move staged
  payloads into place. A failure anywhere rolls back the rows and deletes
  the staging area. Build on chunk E's `FileTree_ActivatePackage`.
- Payloads go through the blob store / path-alias layer (decision 2), so a
  later encrypted store changes where bytes live, not the records. Note:
  **system packages must stay readable before login** (Phase 3 moves login
  before PG); user packages may later sit in the user's encrypted space.
  Say how the layer keeps those two apart.

### 5. Trust

- Repositories: verify `repo.minisig` (minisign over the hpkr) against keys
  shipped in the image; packages: sha256 from the repository, and an
  optional per-package signature for packages installed from a file.
- **Unsigned or unverifiable**: allowed, with a warning in the install
  window that names what is missing. Record the trust state on the
  `packages` row (`signed_by` key id, or `unsigned`), show it in the
  package list, and default unsigned apps to the sandbox with no extra
  capabilities. System-scope install of an unsigned package needs the
  administrator and a second, explicit confirmation.

## Tests

- Host: the resolvables extraction from real hpkg files; the solver on
  fixture repositories (install with dependencies, a conflict reported, a
  removal that would break another package refused, a user package
  satisfying only its owner); release alignment (`kanso_base` R vs R-1);
  trust states (signed, bad signature refused, unsigned warned).
- QEMU guest (own ports): install a package for me as user A, check user B
  cannot see it; install for everyone with the admin password, both users
  see it; a failed transaction leaves no rows and no files; an unsigned
  package installs with the warning and runs sandboxed; uninstall removes
  rows, files and blobs.
- ctest, `link_probe.sh` 0, `shim_audit.sh` 0 unregistered.

## Done when

The solver on VFS state, the base provider generated by the image build,
both install scopes with the window and the helper, transactions, trust,
the tests above with screendumps of the install window, and the 7-item
report. Phase 3 (encryption) is not part of this lane; only keep its door
open as described.
