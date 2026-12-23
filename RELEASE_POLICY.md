# Release Policy

Kanso ships one breaking release per year in December.
Everything else is stable updates.

## Cadence

| Window | What ships | What changes |
|--------|-----------|--------------|
| **December** (2 weeks) | Annual release | New kernel LTS branch, new features, breaking changes allowed |
| **January – November** | Point releases | Bug fixes, security patches, kernel stable updates (e.g. 6.6.x → 6.6.y) only |

## Kernel

Kanso tracks one Linux LTS kernel branch per release year. The kernel
version advances only in the December release. Mid-year updates are
limited to stable point fixes from the same LTS branch.

Current: **Linux 6.6 LTS** (through 2026).

## Versioning

Releases are named by year: **Kanso 2026**, **Kanso 2027**, etc.
Point releases within a year use a dot suffix: **2026.1**, **2026.2**.

## Packages

The package channel for each annual release is frozen at ship time.
New application versions go to the next year's channel unless they are
pure bug fixes. Driver packages follow the same policy.

## What "stable" means

Between December releases, a working system stays working. No new
kernel, no removed drivers, no changed ABIs, no features that require
migration. If it booted in January it boots in November.

## Building an image

Every image that is tested for a release or shipped comes from
`scripts/kanso-release.sh <name>`:

1. Commit and push. The script builds the committed HEAD of
   origin/main, in a clean worktree, never the working tree.
2. Run `scripts/kanso-release.sh Kanso-V1-Beta-R3` (for example).
3. The script rebuilds Kanso and the images with no SSH key, checks
   that the image carries `BUILD_ID=<commit>` in `/etc/os-release` and
   no SSH key, and writes the ISO, the USB image, `COMMIT` and
   `SHA256SUMS` to `~/kanso-release/<name>/`.
4. Test that ISO or USB image, not a dev build. `cat /etc/os-release`
   on the tested machine names the commit.

Dev builds (`kanso-dev.sh`, plain `kanso-buildroot.sh`, `run-qemu.sh`)
carry `BUILD_ID=dev` and are never published.
