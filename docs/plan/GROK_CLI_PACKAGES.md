# Grok brief: command-line apps on Kanso (V4)

Goal for V4, Kanso V1 Beta R4: a person on a fresh install opens Terminal
and gets the Grok and Claude command-line agents from the App Store, or
installs their own tools with pip, cargo or npm, without dev mode.

Read first: `docs/plan/KPAC.md`, `docs/plan/KPAC_LAUNCH.md`,
`docs/plan/SANDBOX.md`, `src/kanso/tools/kanso-jaild.cpp`,
`src/kanso/tools/jail_share.h`, `scripts/kanso-home-setup.sh`,
`src/kanso/tools/kanso-dev.cpp`.

## Why it fails today

A home is FileTree (`/users/<name>`), and FileTree never lets a file run.
That is deliberate. Every Linux command-line installer puts its program in
the home: Grok in `~/.grok/bin` (with links in `~/.local/bin`), Claude
Code in `~/.local/share/claude/versions` (with a link in `~/.local/bin`),
pip, cargo, npm, go, bun and deno in their own dot folders. On a fresh
install all of them end in "Permission denied".

Only dev mode works now (`kanso-dev on`, the admin's password). It links
those folders into ext4 `/data/users/<name>`, bypassing FileTree. Commit
"kanso-home-setup: dev mode makes the Grok and Claude folders on /data"
makes the two official installers work under dev mode with no extra
steps. Tested on the R3 mule: Grok 2.0.25 and Claude Code 2.1.357
install and run. Dev mode stays a developer switch. This brief replaces
it for everyone else.

## Owner decisions (2026-12-23)

1. Store packages for Grok and Claude do not contain xAI's or
   Anthropic's binaries. A package names the vendor URL and a pinned
   SHA-256, and the device downloads the file at install time. Nothing
   of theirs is hosted on kansoos.com.
2. A store command-line app runs jailed. It sees the folder it was
   started in, its own state folder, and what the jail already provides.
   It does not see the rest of the home, except in dev mode: with the
   account's dev mode on, the jail grants the whole home (Part 3). The
   person keeps that choice; it is one deliberate switch.
3. V4 also gets a per-account switch that lets self-installed tools run
   from a fixed list of folders, outside FileTree.

## Part 1: KPac fetched members

A new member kind. The archive carries no bytes for it.

Metadata line, TAB-separated, six fields after the keyword:

```
fetch	<relative TOC path>	<octal mode>	<sha256 hex>	<size bytes>	<https URL>
```

- `kpac create` writes a TOC entry of a new kind with `payload_size` 0,
  plus the URL, SHA-256 and size in the entry's record. The URL is part
  of the signed body, so the owner's signature covers it.
- Bump `format_version` to 2 only for an archive that has a fetched
  member. A v1 reader keeps refusing v2 with `KPAC_ERR_FORMAT`. Update
  KPAC.md's layout, reader algorithm and limits in the same commit.
- `kpac info` and `kpac list` print fetched members with their URL.
- `kpac-activate` (the root helper) downloads each fetched member with
  libcurl, never the `curl` program: https only, TLS verified against
  the image's CA store, redirects only to https, a size cap equal to the
  declared size, a timeout. It checks size and SHA-256, then stores the
  bytes as a blob exactly like an archive member. A wrong size, a wrong
  hash, a refused redirect or no network fails the whole activation, and
  nothing is written (the existing transaction rules).
- The downloaded file is a single file. Vendor tarballs or zips are out
  of scope for V4. Both CLIs ship one ELF.
- The store shows "downloads from <host>" next to the net line before
  install.

## Part 2: the two packages

`kanso-cli-grok` and `kanso-cli-claude`, built from recipes in the tree
(next to the other kpac recipes), each with:

- one `fetch` line for the vendor ELF, at `usr/libexec/kanso-cli/<pkg>/<prog>`;
- `net yes`;
- a new `cli` directive: `cli\t<command>\t<exec path>\t<state folder>`.
  Grok: `cli grok ... .grok`. Claude: `cli claude ... .claude`, plus
  `.local/share/claude` is not needed when the updater is off;
- the environment the program gets in its jail. Claude Code: set
  `DISABLE_AUTOUPDATER=1`. Find Grok's equivalent in its `--help` or
  docs. If there is none, its update attempt fails harmlessly because
  the state folder is granted without exec (below). Say which in the
  report.

CPU level: native Claude Code is a Bun binary, and on the owner's PC
(AMD Phenom II, no SSE4.2) it dies with SIGILL. Claude runs there as
2.1.112, the last npm release with `cli.js`, on Node. Grok is a static
binary and runs on that PC. Add a `cpu` directive (`cpu x86-64-v2`,
`x86-64-v3`) that kpac-activate and the store check against the
machine's CPU flags before downloading, with a clear "this CPU cannot
run <package>" refusal. Report what level each vendor binary needs. A
Node-based Claude package for older CPUs is a separate package, not
part of V4.

Where the URLs come from: read the vendors' install scripts
(`https://x.ai/cli/unified/install.sh`,
`https://claude.ai/install.sh`) to find the versioned download URL and
the published checksum. Use the vendor's checksum where one is
published, and record in the recipe how the pinned hash was obtained.
An update is a new package version with a new pin.

The owner builds, signs and publishes. Do not sign, do not run
`App-Store-Scripts-Tools-Packager/kpac-publish.sh`, do not touch `~/kanso-keys`. Hand the
unsigned archives and the report to the owner.

## Part 3: running a command-line package from Terminal

A store package's program is a FileTree row backed by a 0600 blob, not a
file a shell can exec (KPAC_LAUNCH.md). Terminal therefore needs a
launcher:

- `/usr/bin/kpac-cli`: an ext4 image binary, root-owned.
- Activation of a package with `cli` lines makes, for each command, a
  link `/usr/lib/kanso/cli-bin/<command>` -> `/usr/bin/kpac-cli`, and
  deactivation removes it. Only links, never program bytes, go on ext4.
  `/etc/profile` puts `/usr/lib/kanso/cli-bin` on PATH.
- `kpac-cli` reads its `argv[0]`, opens a pty pair, connects to
  `@kanso/init/jail`, and sends a new request:
  `CLI <package id>`, `ARG <text>...`, `CWD <path>`, `ENV <name>=<value>`
  (allowlist only: TERM, LANG, LC_*, COLORTERM, COLUMNS, LINES),
  then `END`, and passes the pty slave with SCM_RIGHTS.
- It puts its own terminal in raw mode, relays bytes between the terminal
  and the pty master, forwards window size changes (SIGWINCH ->
  TIOCSWINSZ on the master), restores the terminal on every exit path,
  and exits with the status from jaild's `EXIT` line. Ctrl-C and Ctrl-Z
  reach the program through the pty.

`kanso-jaild`, CLI profile:

- Same peer check as LAUNCH: the active session's uid, in that session's
  apps cgroup. Terminal processes must be in that cgroup. Check it.
- The program becomes the session leader on the pty slave
  (`setsid` + `TIOCSCTTY`) inside the jail, as fds 0, 1 and 2.
- Program bytes come from the blob into a sealed memfd and start with
  `fexecve`, as KPAC_LAUNCH.md describes.
- Granted folders, through `jail_share` (which of them run programs: see
  "Granted folders run programs" below):
  - the `CWD` folder, read-write, if it is inside the account's home or
    another folder the account owns. Refuse the home itself, `/`, and
    anything the account does not own. Then the program starts in `/`
    of its jail with an error line on the pty: no silent widening;
  - the package's state folder (`~/.grok`, `~/.claude`), read-write,
    created if missing;
  - nothing else of the home, unless the account's dev mode is on.
- Dev mode grants the home (owner decision, 2026-12-23). When root's
  dev marker for the signed-in account is present (`kanso-dev on`, the
  same marker `kanso-home-setup` checks), or the kernel command line
  has `kanso.dev`, the CLI profile grants the whole home
  `/users/<name>` read-write in place of the `CWD` folder alone. The
  check happens in jaild from the marker, never from anything
  `kpac-cli` sends. The program still runs in the jail, with the same
  system binds and network rule. `kpac-cli` prints one line on the
  terminal before the program starts: "dev mode: <command> can read
  and change your whole home". `kanso-dev off` returns the next launch
  to the folder-only grant.
- The read-only system the jail already binds (`/usr`, the kits, CA
  certificates, `/etc/resolv.conf`), so the agent can run `git`, `sh`
  and the other image tools on the granted folder. Network per `net`.
- `EXIT` when the program ends; closing the connection kills the jail.

### Granted folders run programs (owner requirement, 2026-12-23)

An agent must be able to build in a granted folder and run what it
built, and run scripts and tools there. A folder-only jail that cannot
do that is not acceptable.

- `/users` stays mounted `nosuid,nodev,noexec` on the host. Tracker,
  the browser and anything else outside a CLI jail still cannot run a
  file from a home.
- In the CLI profile only, jaild's copies of the `CWD` folder, and of
  the whole home in dev mode, are exec-capable: `nosuid` and `nodev`
  stay, `noexec` is cleared. The state folder (`~/.grok`, `~/.claude`)
  is granted without exec when it is a separate grant, so a vendor
  self-updater cannot swap in an unpinned program; in dev mode it is
  part of the home and the person has chosen that. Give
  `jail_share`'s clone function an `exec` argument; it sets
  `MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV`, and adds
  `MOUNT_ATTR_NOEXEC` only when `exec` is false. The browser and other
  jails keep calling it with `exec` false. jaild runs as root in the
  initial user namespace, so `mount_setattr` can clear `noexec` on a
  copy it made; check that it does and that the host mount is
  unchanged.
- FileTree must keep the execute bit. With `default_permissions` off,
  the kernel's FUSE driver runs a file only when its attributes show an
  execute bit. Check that `chmod +x` on a file under `/users` is stored
  in FileTree, survives a reboot, comes back in `GETATTR`, and that a
  file `cc` or `cargo build` writes with mode 0755 keeps it. Fix
  whatever is missing in FileTree's FUSE server (`SETATTR` mode,
  `CREATE` mode, `GETATTR` mode). The gate still decides who may open
  the file; the bit only says it is a program.
- `execve` of a program on the FUSE mount pages it in through FileTree.
  Measure: start time of a 10 MB and a 100 MB binary from a granted
  folder against the same file on `/data`. Report both. If FileTree's
  read path is the bottleneck, report that; do not copy programs out of
  FileTree to make them run.

## Part 4: the per-account "command-line tools" switch

`kanso-tools on|off|status` (a new `/usr/bin/kanso-tools`, same shape as
`kanso-dev.cpp`). It takes the signed-in account's own password, goes
through PID 1's account gate, and kanso-accounts keeps root's marker
`/data/kanso/tools/<name>`. A Users preferences checkbox, "Allow
command-line tools", calls the same path.

`kanso-home-setup`, when the marker is root's and present: for this
fixed list only, the folder lives in `/data/users/<name>` and the home
holds a link to it:

```
.local/bin  .cargo  .rustup  .npm-global  go  .bun  .deno  .nvm
.grok  .claude  .local/share/claude
```

Make the folders on `/data` if missing (as dev mode does). When the
switch goes off, remove the links and leave the data. Documents,
Downloads, Desktop and every other entry stay FileTree and cannot run
programs. Dev mode keeps its larger list. With the switch on,
`/etc/profile` also puts `~/.local/bin`, `~/.cargo/bin` and `~/go/bin`
on PATH.

The README and the release notes say plainly that this switch lets
programs in those folders run outside FileTree's permissions.

## Part 5: credentials stay out of packages and images

- No package recipe, stage or archive contains `.grok`, `.claude`,
  `.credentials.json`, `auth.json`, `config.toml` from a real account,
  or any token.
- `scripts/kanso-release-check.py` refuses an image that contains any
  `.grok` or `.claude` folder, or a file named `.credentials.json` or
  `auth.json`, anywhere in the root. Add a self-test case for it.
- Log in only inside the jail, into the state folder of the account
  that runs it.

## Tests (report each result)

1. Unit: a fetched member with a wrong hash, a wrong size, an http URL,
   a redirect to http, or no network fails activation and writes no
   rows and no blob. A good one becomes a blob identical to the vendor
   file.
2. Unit: v1 archives still read; v2 archives are refused by a v1 reader.
3. jaild: a CLI launch on a pty runs `sh -c 'pwd; ls; tty; echo $TERM'`
   and shows only the granted folder; refuses CWD `/`, the home itself,
   and a folder the account does not own.
4. On the mule (R3 base, `kanso-dev.sh --port 2224`, no `kanso.dev` on
   the command line): install both packages with the kpac CLI
   (`printf "admin\npassword\n" | kpac install kanso-cli-grok`), open
   Terminal in a project folder, run `grok --version` and
   `claude --version`, resize the window, Ctrl-C a running command.
   From inside each agent's shell tool, `ls ~/Documents` must fail.
   In the project folder, from the agent's shell tool:
   `printf 'int main(){return 7;}' > t.c && cc t.c -o t && ./t; echo $?`
   prints 7, and `chmod +x run.sh && ./run.sh` runs a script. On the
   host, outside the jail, `./t` in the same folder is still refused.
   Then `kanso-dev on`: the next launch prints the dev-mode line and
   `ls ~/Documents` works and a file written there shows in Tracker;
   `kanso-dev off`: the next launch is folder-only again.
5. `kanso-tools on`, then `pip install --user`, `cargo install` of a
   small crate and `npm install -g` of a small package each run their
   program; `kanso-tools off` removes the links and the programs stop
   being found.
6. `kanso-release-check` passes the V4 images and refuses one with a
   `.claude` folder planted in it.

## Rules

- One function per operation. Files around 2000 lines. No library
  shell-outs (libcurl, not `curl`). State points in affirmative language.
- No general policy framework and no new container manager: extend
  jaild and kpac-activate.
- Never silently weaken isolation to make a program start.
- No libfuse. No postgres from libkanso.
- Do not touch `src/kanso/libs/libkanso/port/Port.h`, `src/haiku-upstream`,
  `src/linux-upstream`, or `docs/plan/lanes/vfs/*`.
- Never copy, print or use `~/kanso-keys`; the owner signs.
- Do not publish to 2026.4; the owner publishes after reading the report.
- Commit as Ailang-author (`GIT_AUTHOR_NAME=Ailang-author
  GIT_COMMITTER_NAME=Ailang-author GIT_AUTHOR_EMAIL=bob@pop-os.lan
  GIT_COMMITTER_EMAIL=bob@pop-os.lan`), no Claude trailer. Stage named
  files only. Never force-push.
- One QEMU window at a time. The R3 mule is port 2224; your own VM stays
  on 2223 and 2225.

## Report

`docs/plan/CLI_PACKAGES_REPORT.md`: what each part changed (files,
commits), each test's result with output, the two pinned URLs and
hashes and where they came from, Grok's update switch, and anything
that did not work.
