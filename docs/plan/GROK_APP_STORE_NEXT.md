# Prompts: finish the App Store

Three prompts, in order. Each one is a separate Grok session and ends in
commits pushed to main. The full design is `GROK_APP_STORE.md` and
`KPAC_LAUNCH.md`. Read both first.

## Where it stands (2026-12-17)

- **Server:** done (Gemini, `~/KansoOS_Wesbite`). `/api/depot/v1/check`,
  `/packages`, `/packages/{name}` and `/depot/files/...` are in
  `kansovcs/web/app.py`, and `deploy/depot_scan.py` builds the catalog.
  The site now calls the store "App Store". `static/depot/2026.4/x86_64/`
  is empty: no package is published yet.
- **kpac:** signing with `kanso-packages-2026`, and install from a file
  descriptor (dd105b3).
- **Depot window:** `src/kanso/apps/depot`, about 3,100 lines (ae37e77,
  3ace3d6). Catalog, categories, search, cached catalog, download,
  password panel, Install and Remove through the helper.
- **Not done:**
  - Updates: the category exists but has no version compare.
  - The shown name is still "Depot".
  - The net jail row.
  - `.kpac` files still open with the old KansoDepot.
  - Launching a store app: "Open is not available yet".
  - No hosted packages.
- `src/kanso/apps/kansodepot` is the HaikuDepot port. It stays out of the
  build because it needs Haiku's package kit, which is not ported. Do
  not revive it. Depot replaces it.

---

## Prompt 1: finish the store window

> Read `docs/plan/GROK_APP_STORE.md`, `docs/plan/GROK_APP_STORE_NEXT.md`
> and `src/kanso/apps/depot`. Finish steps 2–4 of the brief. One commit
> each:
>
> 1. **Shown name "App Store".** Set it in the one place the brief names:
>    the rdef app name and the string constant. The signature
>    `application/x-vnd.Kanso-Depot`, the binary `/usr/bin/Depot` and the
>    Deskbar entry keep their names, except the label the user sees.
> 2. **Updates.** List installed packages whose catalog version is newer,
>    compared with libsolv `pool_evrcmp_str` (libsolv is in the image),
>    never a string compare. The button reads Update. Update installs the
>    newer file, and the helper replaces the rows in one transaction.
>    Add host tests for `1.9` < `1.10`, `1.0-1` < `1.0-2` and an epoch.
> 3. **`.kpac` opens in the App Store.** In
>    `src/kanso/data/mime_db/application/x-vnd.kanso-package`, set
>    `META:PREF_APP` to `application/x-vnd.Kanso-Depot`. Opening a
>    `.kpac` file shows that package's page; installing it still goes
>    through the helper and the signature check.
> 4. **Jail.** The App Store is a catalog entry with the `net` profile:
>    network, its private directory, no `/users`. It reaches the helper
>    only through `\0kanso/kpac`. Check that `/proc/<pid>/root` has no
>    `/users`.
>
> Test in QEMU, signed in, against `https://kansoos.com`. If the live API
> is not up, use the website repo's server locally. An empty catalog must
> show "No packages yet", not an error. Rules: `GROK_APP_STORE.md`
> "Rules". Never touch `~/kanso-keys`.

## Prompt 2: "Open", launching a store app

> Read `docs/plan/KPAC_LAUNCH.md`. Implement it as written:
> - jaild launches store packages: the memfd copy of the executable,
>   the catalog row, the two profiles, and the no-net seccomp filter;
> - `load_image`'s store-package path;
> - the Deskbar entry, and uninstall removing it.
>
> Then enable Open in the App Store. Use the brief's "Proof" section as
> the test. Never weaken isolation to make an app launch: if one cannot
> start inside its jail, it fails with a message. No new daemon and no
> container manager.

## Prompt 3: the first real packages, end to end

> Build two small packages with `kpac`: one GUI app without network
> access, and one app with the `net` capability. Use apps that already
> build in the tree, or in the App Store repo if it is simpler. Requires only
> `kanso_base`.
>
> **Do not sign them.** Stop and tell the owner the exact
> `kpac sign` command and file paths. Only the owner has the signing key
> and its passphrase, and nobody else asks for them. After the owner
> signs, run `App-Store-Scripts-Tools-Packager/kpac-publish.sh` as the owner directs. Then, in
> QEMU, do install, open, update (publish a version bump), remove, and
> try installing an unsigned copy, which must be refused (status 11).
> Put the results in the commit message.
