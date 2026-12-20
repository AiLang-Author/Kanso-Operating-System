# Alpha1 checklist (weekend of 2026-12-19)

Nothing in the repo defined Alpha1 before this file. It is built from a
docs sweep, a ship-path review and the open bugs on the PC. Items marked
"verify" come from a read of the code and are not yet confirmed.

## Decided (2026-12-15)

- License: MIT for Kanso code, BSD 3-clause where that fits better (a
  per-directory choice). Code from others keeps its own license: Haiku MIT,
  Iceweasel and Mail Hound MPL-2.0, Linux GPL-2, glibc LGPL. The image ships
  their notices and a GPL source offer.
- Trademarks: handled the way Haiku handles them.
- Factory logins: the login and setup path is tested and works.
- Artifact: an anyboot image, one file that boots from USB or optical media,
  BIOS and UEFI. The QEMU image is not published.
- Clean-machine test: once the fixes below are in.

## Alpha1 scope

1. Audio: system audio and browser audio (Grok: GROK_CUBEB_MIXER.md steps
   1-3). Webcam and microphone if they land (mic design eda1ac1).
2. Basic functions work: mounting disks, save paths, open and save dialogs,
   the Installer.
3. KPac built, tested and committed (KPAC.md, PACKAGES.md).
4. Every package built and hosted: the system packages and the Kanso Ports
   apps repackaged as KPac packages (PORTS_DESIGN.md, ports-classify/).
5. App store: a client on the hosted repository.
6. License files and notices (above). Done: LICENSE and THIRD_PARTY.md
   (8cdcfe0), Kanso-Ports db43a44b8. Still to do: legal-info in the image.
7. Anyboot image build, plus a gate that fails on `kanso.dev` or an empty
   root password in the published image. The gate is
   `scripts/kanso-release-check.sh`. It also fails on an SSH key or a
   Dropbear host key. An empty root password stays a warning until
   password hashing lands, then it fails the gate.
8. Clean-machine test, then release.

## Should fix

1. Version string: "Alpha1" in the image (`/etc/os-release` or a Kanso
   file), the About box and the image filename. Tag the release.
2. User guide: download, SHA256, write to USB (dd, Etcher, Rufus), disable
   Secure Boot (the EFI stub is unsigned), boot, install.
3. Release notes with known issues and the hardware tested so far (Phenom II,
   R9 290X; the cmdline carries `amdgpu.cik_support=1`).
4. Window-resize crash in Iceweasel and Mail Hound (Renderer thread memmove
    SEGV, intermittent). Ship as a known issue, or fix it.
5. Settings are not saved across sessions (SETTINGS.md S2: Deskbar position
    survives sign-out).
6. Done (c361753): a screenshot saved to the Desktop does not appear in
    Tracker. KMessage read-back rejected messages ending in a string.
7. Done (9bde77d): boot splash stretched on the firmware framebuffer.
    First-boot path checked on the PC.
8. The README is stale: the ports link has no repo, and some status claims
    are old.

## Later (not Alpha1)

- Microphone: the design is approved (eda1ac1); code follows playback.
- CI: ctest (iceweasel_series, init_*, NET_netns, libkpac) plus
  kanso-app-smoke.sh against the release image in QEMU.
- STUB_AUDIT.md unchecked items: confirm whether libkanso supersedes them.
- SANDBOX.md J5 gate. Until J5, release notes must not claim application
  isolation.
- Hibernate, VFS phase 3 encryption, Mail Hound branding, KPac docs.
