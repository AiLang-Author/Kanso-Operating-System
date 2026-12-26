# Brief: command-line tools in the base image and the App Store

Three parts, in order, one commit each step, pushed to main when it
passes. Read `KPAC.md`, `KPAC_LAUNCH.md`, `PORTS_DESIGN.md` and
`GROK_APP_STORE.md` first.

## Part A: the base image

Add to the defconfig. Each one is small, and scripts expect it:

| Tool | Buildroot package (check the name in `~/buildroot/package`) |
|---|---|
| bzip2 | `BR2_PACKAGE_BZIP2` |
| real less | `BR2_PACKAGE_LESS` |
| ss, ip | `BR2_PACKAGE_IPROUTE2` |
| man | `mandoc` if Buildroot has it, otherwise `man-db` |
| pv | `BR2_PACKAGE_PV` |
| dig, host | `BR2_PACKAGE_BIND_TOOLS`, or ldns `drill` if bind is heavy |
| htop | `BR2_PACKAGE_HTOP` (already on the PC, not in the defconfig) |

The real binaries must win over busybox's applets, so check `which less
ss ip` in the guest. Rebuild the image, boot it in QEMU, and check
`[INIT] access OK` is unchanged. Put the image size before and after in
the commit.

## Part B: the cli profile for store packages

The owner decided how a store command-line tool runs:

- **It runs as the user who typed it,** in that user's Terminal session.
  There is no jail with a private directory as for GUI apps: it sees
  exactly what that user sees through FileTree (row security, the gate,
  jails the user is already in), and nothing more.
- **Network only when the package says so.** Use the kpac `net yes|no`
  field (e3b791b). A `net no` tool gets the no-net seccomp filter that
  jaild already has.
- **No setuid and no file capabilities,** ever. A tool that needs root
  (tcpdump, iotop, raw-socket nmap) works when the admin runs it, and
  fails cleanly for everyone else.
- **Commands are on PATH as `/pkg/bin/<command>`.** kpac-activate makes
  that link when the package installs and removes it at uninstall, in
  the same transaction as its rows (the Deskbar tab lines work the same
  way). Add `/pkg/bin` to the default PATH for every account.
- **Mark the package kind:** a `kind cli` line in the kpac meta, read by
  kpac-activate and shown in the App Store ("Command-line tool"). A cli
  package has no Deskbar entry.
- **Nothing bypasses FileTree.** No new daemon, no new policy framework.

Test: install a cli package, run it as two accounts, and check that each
sees only their own files. Check that `net no` really has no network.
Uninstall it: the link and its rows are gone.

## Part C: the ports, built and in the store

### The pipeline (do this first)

`App-Store-Scripts-Tools-Packager/kpac-port.sh <category/port>`:
- builds the port from `~/Kanso-App-Store` with Buildroot's toolchain;
- installs it into a staging prefix;
- copies in every shared library it needs that is not in `kanso_base`
  (check with `readelf -d` against the image's `/usr/lib`);
- writes the meta (`kind cli`, `net yes|no`, version, summary,
  category);
- runs `kpac create`.

It **does not sign.** Each port also produces a source tarball (the
exact upstream source plus Kanso's patches) next to the `.kpac`. GPL
packages are published with their source.

### First wave

Prove the pipeline with these six, which have no dependencies:
**btop, fzf, fd, ncdu, mtr, 7zip**. Then do the rest:

| Group | Ports |
|---|---|
| Shell | zsh, fish, zoxide, starship, screen |
| Files | bat, eza, rclone, restic |
| System | sysstat, hyperfine |
| Network | iperf3, socat, netcat (openbsd), aria2, nmap, bind-tools |
| Media | ffmpeg (CLI), ImageMagick, exiftool, sox, flac, lame |
| Data/text | yq, miller, sd, tokei |

### Second wave

- **Developer Tools**, one package: gcc, binutils, make, cmake, ninja,
  pkg-config, and headers for `kanso_base`, so it builds C/C++ on Kanso.
- gdb, valgrind, ltrace.
- Languages: perl, lua, node, go, rust (rustup or the toolchain tarball).
- pandoc, yt-dlp.

### For each port

1. Download the upstream release tarball and check its checksum. If
   HaikuPorts has a recipe, use its patches. Put the port in
   `Command-Line-Tools/<port>/`. Record the license in
   `THIRD_PARTY.md`. Commit to the App Store repo.
2. Build it with `kpac-port.sh` and run it in QEMU, as a plain user, from
   Terminal. If it fails, fix it with a patch, not a shim (`CLAUDE.md`
   "No shoehorning").
3. Collect the built `.kpac` files and source tarballs in
   `~/kanso-kpac-out/<wave>/`.

### Signing and publishing

**Stop at each batch and tell the owner.** Only the owner signs. Never
touch `~/kanso-keys`, and never ask for the passphrase. Give the exact
`kpac sign` command for the batch. After the owner signs:
- run `App-Store-Scripts-Tools-Packager/kpac-publish.sh` as the owner directs;
- check that the App Store lists them;
- install one, run it, update it and remove it in QEMU.

Batches of about ten.

## Rules

- Packages need only `kanso_base` and ship any other library.
- Test in QEMU, signed in, as a plain user, not root.
- Do not build or run the GPU programs in AILang `dev/compiler-regression`.
- Report each batch: what built, what failed and why, and the sizes.
