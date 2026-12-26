# CLI packages report

Work for `docs/plan/GROK_CLI_PACKAGES.md`. Local `main` in
`/home/bob/kanso-wt/main`, on top of `5b31094a` (granted folders run
programs inside a CLI jail). These commits are not pushed. `origin/main`
also has `39054d9c` (Terminal closes the tab when its shell exits) and
`72d2880d` (accounts log in with bash), so a push is not a fast-forward.
Nothing was signed. `App-Store-Scripts-Tools-Packager/kpac-publish.sh` was not run. Nothing was
published to 2026.4. `~/kanso-keys` was not used.

## Commits

`45e23caf1eaaa7f47cab512a8fe4da71d38abb81`
kpac: format v2 fetched members

- `docs/plan/KPAC.md`
- `src/kanso/libs/libkpac/kpac_create.cpp`
- `src/kanso/libs/libkpac/kpac_internal.h`
- `src/kanso/libs/libkpac/kpac_read.cpp`
- `src/kanso/libs/libkpac/kpac_util.cpp`
- `src/kanso/libs/libkpac/tests/kpac_fetch_tests.cpp`

A fetch line is a TOC member with no bytes. The URL, the SHA-256 and
the declared size are in the signed body. `format_version` is 2 only
when an archive has one of those members. A v1 reader refuses v2 with
`KPAC_ERR_FORMAT`. The in-archive raw limit stays 256 MiB. A fetched
member may be up to 512 MiB.

`1462047bd172a127cb328789d786200ed8535872`
kpac: download fetched members at activation

- `src/kanso/libs/libkpac/CMakeLists.txt`
- `src/kanso/libs/libkpac/vfs/activate.cpp`
- `src/kanso/libs/libkpac/vfs/cli_launch.cpp`
- `src/kanso/libs/libkpac/vfs/cli_launch.h`
- `src/kanso/libs/libkpac/tests/kpac_activate_tests.cpp`
- `src/kanso/libs/libkpac/tests/kpac_fetch_fill_tests.cpp`
- `src/kanso/tools/kpac-activate/apply.cpp`
- `src/kanso/tools/kpac-activate/main.cpp`
- `src/kanso/tools/kpac-activate/kpac_fetch.cpp`
- `src/kanso/tools/kpac-activate/kpac_fetch.h`
- `src/kanso/tools/kpac-activate/CMakeLists.txt`
- `src/kanso/apps/depot/Inspect.cpp`
- `src/kanso/apps/depot/Inspect.h`
- `src/kanso/apps/depot/DepotWindow.cpp`
- `src/kanso/apps/depot/DepotWindow.h`
- `src/kanso/apps/depot/CMakeLists.txt`
- `src/kanso/apps/depot/tests/catalog_test.cpp`

Activation fetches each member with libcurl, checks the size and the
SHA-256, and stores a blob. The command becomes a link
`/usr/lib/kanso/cli-bin/<command>` to `/usr/bin/kpac-cli`. The program
bytes stay a blob. The store refuses a CPU the package names and shows
the download host before install. `DepotWindow.cpp` is in this commit
and was not compiled: it needs the Haiku kits. `Inspect.cpp` compiled.
`catalog_test` printed `ok` and exited 0 (`net v2`, host `x.ai`, CPU
level 0).

`6f4d9b0cb86875d906157f42ffa67b404c956e8e`
jaild: run a store CLI in the folder it was started

- `src/kanso/tools/jail_share.cpp`
- `src/kanso/tools/jail_share.h`
- `src/kanso/tools/kanso-jaild.cpp`
- `src/kanso/tools/kanso-jaild-cli.cpp`
- `src/kanso/tools/kanso-jaild-cli.h`
- `src/kanso/tools/kanso-jailshare-check.cpp`
- `src/kanso/tools/kpac-cli.cpp`
- `src/kanso/tools/kanso-cli-jail-check.cpp`

A CLI request carries the pty and the package name. The program is the
sealed package blob. The working folder is an exec-capable copy. The
state folder stays non-executable. Dev mode grants the whole home.
The cmake lines that build these files are in the next commit, with
`kanso-tools`.

`9ede24aee57c9e68512f413e1f30e0bcdc932e33`
kanso-tools: let self-installed programs run outside FileTree

- `src/kanso/tools/kanso-tools.cpp`
- `src/kanso/tools/CMakeLists.txt`
- `src/kanso/tools/kpac/recipes/kanso-cli-grok.meta`
- `src/kanso/tools/kpac/recipes/kanso-cli-claude.meta`
- `src/kanso/init/Accounts.ailang`
- `src/kanso/init/CMakeLists.txt`
- `src/kanso/init/tests/home_setup_test.sh`
- `src/kanso/init/tests/run_ftk_tests.sh`
- `scripts/kanso-home-setup.sh`
- `scripts/kanso-stage.sh`
- `scripts/kanso-release-check.py`
- `config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/etc/profile.d/kanso-pkg.sh`
- `src/kanso/preferences/users/UsersWindow.h`
- `src/kanso/preferences/users/UsersWindow.cpp`
- `src/kanso/preferences/users/Accounts.h`
- `src/kanso/preferences/users/Accounts.cpp`
- `src/kanso/preferences/users/AccountDialogs.h`
- `src/kanso/preferences/users/AccountDialogs.cpp`
- `README.md`
- `docs/plan/SHIP_RELEASE.md`

The password gate writes one marker, `/data/kanso/tools/<name>`. Home
setup links a fixed list from `/data/users/<name>` into the home:
`.local/bin`, `.cargo`, `.rustup`, `.npm-global`, `go`, `.bun`,
`.deno`, `.nvm`, `.grok`, `.claude`, `.local/share/claude`. Documents,
Downloads and Desktop stay in FileTree. Turning the switch off removes
the links and leaves the data. With the marker on, the profile prepends
`$HOME/.local/bin`, `$HOME/.cargo/bin` and `$HOME/go/bin`, after
`/usr/lib/kanso/cli-bin` and `/pkg/bin`. Dev mode still uses its larger
list and does not extend PATH. The Users checkbox "Allow command-line
tools" calls the same gate. That preferences code was not compiled.

## Pins

Re-fetched 2026-12-23. The ELF binaries were not downloaded in full.
The Grok size is the vendor `Content-Length`. The Grok hash is the
vendor checksum file. The Claude size and hash are the manifest.

Grok `2.0.25`. Checksum file
`https://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64.sha256`
contains:

```
beab55874d800d0c12946f349f2508e83c64cf4773c03f377611dafcf30e6f6f  agent-host-2.0.25-linux-x86_64
```

URL `https://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64`,
339821208 bytes. A fetch of that ELF stopped after 54856580 of
339821208 bytes (`curl: (28)`); the header had already given the
length. No `cpu` line (level 0). The package sets
`GROK_DISABLE_AUTOUPDATER=1`. State folder `.grok`. Command `grok`.

Claude `2.1.357`. Manifest
`https://downloads.claude.ai/claude-code-releases/2.1.357/manifest.json`,
`platforms.linux-x64`: checksum
`13a0a73b1ffac5dd027d6ae91715fe2d23f5c64d6a48ddf70b7012f9ece5dc62`,
size `326443696`, binary field `claude` (a filename). URL
`https://downloads.claude.ai/claude-code-releases/2.1.357/linux-x64/claude`.
`cpu x86-64-v2`: this Bun build needs SSE4.2, which the Phenom II does
not have. A Node build for that CPU is a separate package and is not
in V4. The package sets `DISABLE_AUTOUPDATER=1`. State folder
`.claude`. Command `claude`.

## Unsigned archives

Created with the rebuilt `kpac` and left outside the git tree. Both
print `signature absent`. Neither archive contains `auth.json`,
`.credentials.json`, or `config.toml`. The state-folder names `.grok`
and `.claude` are on the `cli` line, which the package needs.

`/home/bob/kanso-kpac-out/cli/kanso-cli-grok-2.0.25-x86_64.kpac` (897 bytes):

```
kpac	2	kanso-cli-grok	2.0.25	x86_64	Grok command-line agent
member	fetch	0755	339821208	beab55874d800d0c12946f349f2508e83c64cf4773c03f377611dafcf30e6f6f	usr/libexec/kanso-cli/kanso-cli-grok/grok	https://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64
kind	cli
cli	grok	/usr/libexec/kanso-cli/kanso-cli-grok/grok	.grok
env	GROK_DISABLE_AUTOUPDATER=1
signature	absent
```

`/home/bob/kanso-kpac-out/cli/kanso-cli-claude-2.1.357-x86_64.kpac` (937 bytes):

```
kpac	2	kanso-cli-claude	2.1.357	x86_64	Claude Code command-line agent
member	fetch	0755	326443696	13a0a73b1ffac5dd027d6ae91715fe2d23f5c64d6a48ddf70b7012f9ece5dc62	usr/libexec/kanso-cli/kanso-cli-claude/claude	https://downloads.claude.ai/claude-code-releases/2.1.357/linux-x64/claude
kind	cli
cli	claude	/usr/libexec/kanso-cli/kanso-cli-claude/claude	.claude
cpu	x86-64-v2
env	DISABLE_AUTOUPDATER=1
signature	absent
```

`kpac list` printed the same fetch lines, including the URLs. There is
no `kpac info --max` flag. `kpac info --max 1` prints `kpac: usage`.
v1 refusal of a v2 archive is the library test `kpac_open_max`, which
passed earlier (`kpac fetch tests ok`, `kpac_tests ok`).

## Tests

1. Fetch fill and PostgreSQL activation. Passed earlier this session,
   not re-run after the jail work. Fill printed `kpac fetch fill tests ok`:
   an http URL is `META` with no download, offline is `IO`, a redirect
   is `META`, a long body and a same-size wrong body are `CHECKSUM`,
   exact bytes are `OK`, and a failure leaves the raw member empty.
   The PostgreSQL activation test exited 0. Empty raw is `IO`. A wrong
   size or a wrong hash is `CHECKSUM`, with no new blob and no package
   rows. Good bytes become a blob, a symlink
   `KANSO_CLI_BIN/fetchcli` to `/usr/bin/kpac-cli`, and an index of
   package, exec path, state, net, cpu, env and blob. No ELF is written
   under `KANSO_CLI_DIR`. Deactivate removes the link and the index.

2. Format v1 and v2. Passed earlier: `kpac fetch tests ok` and
   `kpac_tests ok`. A v1 open of a v2 archive fails. After the `kpac`
   rebuild, `kpac create`, `kpac info` and `kpac list` of both recipes
   succeeded. Output is in the archive section above.

3. CLI jail on the host. Passed earlier, not re-run after the commit.
   `unshare -rm /tmp/kanso-cli-jail-check /tmp/kpac-cli` exited 0 and
   printed `kanso-cli-jail-check ok`. The run covered an exec-capable
   copy, cwd `/`, the home itself, an unowned folder, `--version`
   (exit 512, accepted), a project folder, dev mode, and `kpac-cli` in
   both modes. In the project the view was `PWD=/work`,
   `HOME=/home/root`, `TERM=xterm`, `LINES=3` (the package value beat
   the client's `LINES=9`), `LS=note run.sh t` (a neighboring `secret`
   was absent), Documents missing, `STATE=marker`, `HOMEFILES=.grok`,
   `SECRETHOME=no`, `TEXIT=7`, window size 24x80 inside the jail and
   40x120 through `kpac-cli`, `EXEC=grok`. Dev mode then showed
   `PWD=/home/root/proj`, `SECRETHOME=yes`, `Documents/hello`, the
   `DEV` reply, and `dev mode: grok can read and change your whole home`.
   Removing the marker made the next launch folder-only again. CWD `/`,
   the home itself, and `/root` (uid 65534 inside the user namespace)
   start at `/` with `kpac-cli: this folder is not granted`.

4. Mule QEMU (port 2224): not run. No QEMU was started.

5. `pip install --user`, `cargo install`, and `npm install -g` on a
   Kanso image: not run.

6. `kanso-release-check` of a real V4 image: not run. The script's
   self-test was run. See below.

Home setup. `src/kanso/init/tests/home_setup_test.sh` printed:

```
PASS: dev mode links agent state into /data and says so
PASS: without kanso.dev nothing in the home leads into /data
PASS: kanso-dev's marker turns dev mode on without kanso.dev
PASS: only root's marker counts; without it dev mode is off
PASS: kanso-tools links the fixed list and leaves documents in FileTree
PASS: dev mode keeps its larger list; tools returns to the fixed list
PASS: only root's tools marker counts; off removes the links and leaves the data
```

Profile PATH. The first smoke printed `FAIL tools path` because `go/bin`
ended up first. The loop now walks `go/bin`, `.cargo/bin`, `.local/bin`
so each prepend leaves `.local/bin` at the front. The retest printed
`PASS order`, `PASS path without marker`, `PASS path once`,
`PASS symlink marker`, and `PASS foreign owner`. A symlink marker and a
marker owned by uid 0 (when `KANSO_TOOLS_OWNER` is the current uid) do
not extend PATH. Dev mode does not extend PATH.

`kanso-tools` from cmake (`build/src/kanso/tools/kanso-tools`) built
clean. `status` with no marker printed `off`. A bad argument count
exits 2 with `usage: kanso-tools on|off|status`.

Account gate. A private Postgres 16 on `127.0.0.1:54337` (trust, db
`kanso`, pgcrypto, roles `ailang_system_role` and `display_server`)
served `build/src/kanso/init/kanso-accounts` on an abstract socket.
Output:

```
NOTICE:  role "display_server" has already been granted membership in role "ailang_system_role" by role "bob"
PASS dev gate
off
status_without_marker:0
PASS tools gate
GATE_OK
```

A wrong password writes no marker and does not run home setup. The
right password writes a marker whose contents are `on`, and home setup
runs as the current user. Dev's message contains `bypass FileTree`.
Tools' message contains `outside FileTree`. Off removes the marker.
The guest account is refused for both. The `NOTICE` is the role grant
already existing. `status` printed `off` because that run did not set
`KANSO_TOOLS_DIR` and the real marker directory has no file for this
account.

`run_ftk_tests.sh` was started with the six binaries, including
`kanso-tools`. It printed the FileTree passes through vim, then
`FAIL: git commit -a` at `gitc commit -q -am second`
(`run_ftk_tests.sh` line 268). The first `git commit -q -m first` had
succeeded. The tools block is later in that script and did not run.
This session did not change `FileTree.ailang`. The git assertion was
left as it is. The suite did not pass. The standalone gate above is
the evidence for the tools protocol.

Release check. `scripts/kanso-release-check.py --self-test` does not
exit 0. After the symlink argument order was corrected (`symlink
/.grok /etc` creates `/.grok`), the new cases passed:

```
self-test ok: .claude folder is refused
self-test ok: .grok symlink is refused
self-test ok: auth.json is refused
self-test ok: squashfs .claude folder is refused
self-test ok: squashfs auth.json is refused
self-test ok: keyless image passes ([])
```

The same run still fails one check that this change did not add:

```
self-test FAIL: reader matches debugfs /root/.ssh/authorized_keys (0 bytes)
```

`Ext4.walk` of that path on `~/kanso-br/images/rootfs.ext2` returns
nothing. `debugfs cat` of the same path returns an empty body and exit
0. `read_text_file` and `walk` were not edited. The compare was not
weakened. `config.toml` is not refused.

FileTree execute-bit timing of 10 MB and 100 MB binaries was not run.
`findmnt /users` printed `NO_USERS_MOUNT`.

`DepotWindow.cpp` was not compiled. The Users checkbox was not compiled.
QEMU tests 4, 5 and 6 were not run.
