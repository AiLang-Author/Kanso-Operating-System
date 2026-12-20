# Lane plan: finish dependencies phase 2 (Parts E–H)

The brief is `docs/plan/GROK_DEPS_1_BUILD.md`, Parts D–H. It is the spec.
This file is only the order of work. Part D, the solver, is done and
pushed (6a98a05). Phase 1 is done (0bc5ba4, 1ca1dea; Kanso-Ports
63d955769).

Each step ends in one commit that builds and passes its tests. Push each
step after its check passes. The owner tests each one in the dev VM as it
lands, so do not batch them.

## Before step 1

- Commit or set aside the App Store layout work (`DepotWindow.cpp/.h`,
  `GROK_APP_STORE_LAYOUT.md`). Step 4 edits the same files.
- Commit the live ISO change (`src/kanso/live/init.c`) on its own, with
  its own message.
- Pull. Work on main.

## Step 1: the shared install code in libkpac

Put the code that both the App Store and `kpac` will call in libkpac, not
in either program:

- load the cached catalog into a solver pool;
- make a plan with the existing `kpac_solv_plan`;
- list the files to download, with their sha256 and sizes;
- turn the plan into sentences ("also installs …", "also removes …").

**Check:** unit tests with a catalog fixture: install with two
dependencies, remove with an orphan, update, conflict, missing require.
Each test checks the plan, the download list, and the sentences.

## Step 2: the helper takes a transaction (Part E)

In `kpac-activate --helper` (socket `@kanso/kpac`):

- **`PLAN`:** a dry run. No password needed, nothing changes. It returns
  the plan, or `NEED` lines.
- **`APPLY`:**
  - Authentication is the existing `INSTALL` code, reused, not copied.
  - It takes up to 64 file descriptors over `SCM_RIGHTS`.
  - It verifies every signature before it stages anything.
  - It solves the job from the verified files, the installed set and
    `/usr/share/kanso/base-provides` only. Never from the catalog.
  - It stages everything in order, then commits. On any failure it rolls
    everything back.
  - It records `install_reason`.
  - Packages installed as dependencies get `installed_by = 'system'`.
- The existing `INSTALL` and `ACTIVATE` requests keep working unchanged.

**Check:**

- Helper tests for parsing (bad counts, more than 64 fds, a missing
  `JOB`).
- A rollback test: four packages, the third fails, and afterwards the
  disk and the database are exactly as before.
- An unsigned file in an `APPLY` request is refused, and nothing changes.

## Step 3: `kpac install / remove / update / plan` (Part F, CLI)

- The commands use step 1 to make the plan and download, and step 2 to
  apply it.
- They prompt for the password the way the App Store's helper path does
  today.
- `kpac install ./file.kpac` solves that file's requirements and downloads
  what is missing.
- `kpac plan …` changes nothing.

**Check:**

- In the dev VM, `kpac plan install btop` prints a one-package plan.
- `kpac install btop`, then `kpac remove btop`, work end to end against
  the 2026.4 channel.

## Step 4: the App Store (Part F, GUI)

- It shows the plan before anything happens, with the total size.
- It checks each download's sha256. A mismatch stops before the helper
  is asked.
- It sends one `APPLY` with every file.
- It shows "Installed for other apps", "Used by: …", and Remove disabled
  with the reason.
- `NEED` from the helper gives "the catalog is out of date, try again
  later", with no retry loop.

**Check:**

- `ctest` for depot.
- `scripts/kanso-app-smoke.sh Depot`.
- In the dev VM: install and remove Ardour and one CLI tool from the
  App Store. Take a screenshot of the plan dialog.

## Step 5: test packages and the test channel (Part G)

- Build `kpac-test-libhello1`, `kpac-test-hello`, `kpac-test-hello2` and
  `kpac-test-conflict` with the phase 1 producers.
- Put them, unsigned, in `/home/bob/kanso-kpac-out/deps-phase2-test/`, and
  tell the owner the signing command. Do not sign them yourself. Never
  touch the key or the passphrase.
- Ask Gemini for the `test` channel (`os_version=test`) on kansoos.com.
  The owner uploads the signed files there.
- `/etc/kanso/depot-channel`, root-only, selects the channel. Add a rule
  to `scripts/kanso-release-check.sh` (ae9434b) that fails an image
  containing that file.

**Check:** `kanso-release-check.sh` fails an image that has the channel
file and passes one without it.

## Step 6: the full test in the dev VM (Part H)

Run every point of Part H in the brief:

- the hello / hello2 / library / conflict sequence in the App Store,
  then the same in `kpac`;
- the tampered catalog;
- Ardour and a CLI tool still install as before;
- `find / -xdev -uid 1000` outside `/users`, `/data`, `/home` and `/tmp`
  is empty.

Take a screenshot of each step. Write the results in
`docs/plan/DEPS_PHASE2_REPORT.md` and commit it.

## Dev VM

- `~/kanso-vm/kanso-dev.img`, launched with `~/kanso-vm/run.sh`. SSH:
  root on 127.0.0.1:2223. The admin password is `password`.
- Push with `scripts/kanso-dev.sh` only. It copies as root. Never copy
  into the guest another way.
- `/sbin/init` changes need a reboot from the Start menu, not killing
  QEMU.
- The VM already has `/usr/share/kanso/base-provides` and the 2026.4
  `/etc/os-release`.

## Rules

- Commit as Ailang-author, bob@pop-os.lan, with no AI trailer. Stage named
  files only.
- One function per operation. Files around 2000 lines.
- Never trust the catalog for what the helper decides.
- Do not add a signing key. Do not skip signature checks.
- Do not install to new folders; that is phase 3.
- Do not upload a GitHub release image, and do not publish to kansoos.com
  2026.4.
