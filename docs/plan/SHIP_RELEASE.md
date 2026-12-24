# SHIP_RELEASE — How to ship a Kanso OS release

The complete path from code to a published GitHub release. Every step is
here so it can be followed without guessing.

## 1. Freeze

Pick a commit on `main`. Nothing lands after this commit until the
release is published. Tag it mentally; the actual git tag is the release.

## 2. Build

```sh
cd ~/kanso-wt/main
KANSO_SSH_PUBKEY=/nonexistent/no-key.pub scripts/kanso-buildroot.sh usb
```

This produces:
- `~/kanso-br/images/kanso-usb.img`
- `~/kanso-br/images/kanso-live.iso`

**KANSO_SSH_PUBKEY must be set.** Without it, your SSH public key is
baked into the image. This was a real bug in Beta R1.

## 3. Gate

```sh
scripts/kanso-release-check.sh ~/kanso-br/images/kanso-usb.img
scripts/kanso-release-check.sh ~/kanso-br/images/kanso-live.iso
```

Both must exit 0 with no PROBLEM lines. If either fails, fix the
problem and go back to step 2.

`kanso-tools on` lets programs in `.local/bin`, `.cargo`, `go`, and the
other tool folders run outside FileTree's permissions.

## 4. Test

Follow `docs/plan/TEST_IMAGES.md`:
1. QEMU boot matrix (8 modes: 4 USB + 4 ISO).
2. App smoke test.
3. Manual login + desktop check in a headed QEMU.

All 8 boots must reach the login screen. No panics, no Init segfaults.

## 5. Stage

```sh
mkdir -p ~/kanso-release/<TAG>
cp ~/kanso-br/images/kanso-live.iso ~/kanso-release/<TAG>/<TAG>-live.iso
xz -9 -k ~/kanso-br/images/kanso-usb.img
cp ~/kanso-br/images/kanso-usb.img.xz ~/kanso-release/<TAG>/<TAG>-usb.img.xz
cd ~/kanso-release/<TAG>
sha256sum * > SHA256SUMS
```

Verify the checksums:
```sh
sha256sum -c SHA256SUMS
```

## 6. Write release notes

Create a notes file (e.g. `notes.md`). Include:

- **One-line summary** of what this release is.
- **Date notes** for any replaced files (if re-uploading).
- **Beta/alpha warning** if applicable: "Expect bugs. Report them."
- **Please help** section: link to Issues, what to include in reports,
  code contributions welcome with testing and AGENT guidelines.
- **Downloads**: each file, what it is, how to write it, RAM requirement.
- **First boot**: credentials, Secure Boot note, SSH status.
- **What's new**: short list.
- **Known problems**: honest list of what's broken.
- **Source**: commit hash. Third-party licence file.

## 7. Create the GitHub release

```sh
COMMIT=$(git rev-parse HEAD)   # or the freeze commit
TAG=Kanso-V1-Beta-R1           # the release tag

gh release create "$TAG" \
  -R AiLang-Author/Kanso-Operating-System \
  --target "$COMMIT" \
  --prerelease \
  --title "$TAG" \
  --notes-file notes.md \
  ~/kanso-release/$TAG/$TAG-live.iso \
  ~/kanso-release/$TAG/$TAG-usb.img.xz \
  ~/kanso-release/$TAG/SHA256SUMS
```

Notes:
- `--target` needs the full 40-character SHA (short SHA gives a 422 error).
- `--prerelease` for betas and alphas.
- The ISO is uploaded uncompressed (users write it directly).
- The USB image is xz-compressed (users decompress while writing, or tools
  like Etcher handle `.xz` natively).

## 8. Verify

- Download each file from the release page.
- Check SHA256 matches.
- Boot the downloaded ISO in QEMU to confirm it works.

## 9. Update release notes (post-publish)

If a file is replaced after publishing:

```sh
gh release upload "$TAG" \
  -R AiLang-Author/Kanso-Operating-System \
  --clobber \
  ~/kanso-release/$TAG/$TAG-live.iso \
  ~/kanso-release/$TAG/SHA256SUMS

gh release edit "$TAG" \
  -R AiLang-Author/Kanso-Operating-System \
  --notes-file notes.md
```

Add a dated note to the top of the release notes explaining what changed
and that anyone who downloaded earlier should get the new file.

## Checklist

```
[ ] Code frozen on main
[ ] Built with KANSO_SSH_PUBKEY=/nonexistent/no-key.pub
[ ] Gate passed on USB image (no PROBLEM lines)
[ ] Gate passed on ISO (no PROBLEM lines)
[ ] QEMU boot: USB BIOS USB bus
[ ] QEMU boot: USB BIOS AHCI
[ ] QEMU boot: USB UEFI USB bus
[ ] QEMU boot: USB UEFI NVMe
[ ] QEMU boot: ISO BIOS CD
[ ] QEMU boot: ISO BIOS raw disk
[ ] QEMU boot: ISO UEFI CD
[ ] QEMU boot: ISO UEFI raw disk
[ ] App smoke test passed
[ ] Manual login + desktop verified
[ ] SHA256SUMS generated and verified
[ ] Release notes written (known problems honest)
[ ] Release created on GitHub
[ ] Downloaded files verified against SHA256SUMS
```

## Security rules

- **No SSH keys in release images.** Always build with
  `KANSO_SSH_PUBKEY=/nonexistent/no-key.pub`.
- **No signing keys in the image.** The private key
  (`~/kanso-keys/kanso-packages-2026.key`) never leaves the build machine.
  Only the public key is in the rootfs overlay.
- **Root is locked** in the USB image (password field is `!`).
- **Never force-push** the release tag.

## Files

| Path | Purpose |
|------|---------|
| `docs/plan/BUILD_IMAGES.md` | How to build |
| `docs/plan/TEST_IMAGES.md` | How to test |
| This file | How to ship |
