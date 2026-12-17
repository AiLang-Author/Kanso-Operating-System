# Launching an installed KPac

Revised after review. jaild installs the no-net seccomp filter below. The memfd copy of a store executable, the catalog row, and `load_image`'s store-package path are still this design.

`a498d11` starts `kpac-activate --helper` from `kanso-boot.sh` and detaches it. That start is not the design. The implementation removes it. `kanso-svc` owns the helper, as below.

## The gap

`kpac_activate` stores a store package as catalog rows and as `/data/blobs/{uuid}.blob` (mode `0600`). The applet path `/usr/bin/<Name>` is a `files` row. It is not a file on ext4. `load_image` calls `access(argv[0], X_OK)` and then `execve` of that path, so nothing can start the package.

An image or system package keeps the path it has today. StyledEdit, Iceweasel, and Mail Hound stay ext4 binaries. Iceweasel and Mail Hound stay on their existing `sandboxes.tab` lines. This design does not move them onto a memfd.

## Who launches a store package

Every store package is started by `kanso-jaild`'s root worker. `load_image` does not `fexecve` one on the host and does not take the `ExecSuspended` exit for one.

Deskbar is unchanged. A menu entry is an `applications` row. `FtSrv_DoApps` returns `section`, `name`, `path`, `signature`, and the icon. The roster calls `load_image` on that path.

`load_image` distinguishes the two kinds of path:

- A regular file on ext4 is an image or system binary. Today's exit stays: a `sandboxes.tab` match asks jaild to `execve` that file, and anything else uses `ExecSuspended`.
- Anything else that the VFS lists as an installed package's executable is a store package. `load_image` asks jaild and does not exec. The worker resolves the path in the VFS, reads the blob that row names, and builds the process described below.

The FileTree socket rejects a read above 1 MiB, and `KPAC.md` already says a package payload does not travel on that socket. The worker resolves the path through the VFS, then reads `/data/blobs/{uuid}.blob` itself. It does not call `FtSrv_DoRead` for the program bytes.

Activation sets `packages.binary_path` to the exec path and `packages.net` to the header value. It ensures a `sandboxes` row whose id is the package name, for both profiles, so the existing `LAUNCH <id>` request still reaches jaild. The row keeps `kind` `quarantine` and `root_path` `/data/sandboxes/` plus the package name, which is the line Init already writes. The profile comes from `packages.net`, not from a new kind. If that id already belongs to another package, activation returns `KPAC_ERR_META` and writes nothing. After commit it rewrites `/run/kanso/sandboxes.tab` the way Init does, and the program row's fourth field is `no` when `packages.net` is 1. Deactivate deletes the sandbox row this activation inserted, clears `binary_path` and `net`, and rewrites the tab. An image package's row is left as it is. The worker reads that fourth field. It does not open the archive again.

## The executable

The root worker, before `pivot_root` and before it drops privilege, writes the executable into a memfd. It then seals the memfd with `F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL`. The seal is applied after the bytes are written. `RunProgram` keeps that descriptor, does not close it in the `close_range` that drops every other descriptor above 2, and starts it with `fexecve` (`execveat` with `AT_EMPTY_PATH`). Seccomp already allows `execveat`.

The image glibc stays `PT_INTERP`. Kits stay the image copies on the binds jaild already provides. `libbe.so` is not a package member.

`fexecve` does not give the process a path. `$ORIGIN` is not `/usr/bin/<Name>`, and `/proc/self/exe` is not that path either. The thin executable's `$ORIGIN/../lib/kanso/apps` entry therefore does not find the app module.

## Shared libraries

A shipped shared object, including the app module `lib/kanso/apps/<Name>.so`, is read the same way as the executable. The worker writes it under its file name on a private tmpfs mounted at `/pkg` (`nosuid`, `nodev`, executable). The jail's `/tmp` stays `noexec` and is not used. `/pkg` is on `LD_LIBRARY_PATH` for that one exec, which is how `<Name>.so` is found after `$ORIGIN` stops working. `/pkg` dies with the mount namespace. A package that ships no shared object mounts nothing. The `no net` profile still puts that tmpfs in its own mount namespace, so the mount does not appear on the host.

Nothing under this directory is written to ext4.

## The logical path

libkanso reports the logical path `/usr/bin/<Name>` for the `B_APP_IMAGE` of a store package. `get_app_path`, the `app_info` ref, and the registrar's entry ref use that path. They do not use the memfd name.

`BResources` reads the `.kanso.rsrc` section of that logical path through the VFS, from the member blob. It does not open an ext4 file at `/usr/bin/<Name>`, because activation has already refused to install when that file exists.

## Two profiles

The package carries one net capability. Header `u16` at offset 106, formerly `reserved0`, is `0` for network allowed and `1` for no network. Any other value is `KPAC_ERR_FORMAT`. The metadata line is `net yes` or `net no`. A missing line is `net yes`. The store shows `net` or `no net` from this field before install.

Both profiles are built by the same jaild root worker. Neither profile adds a cgroup rule. The net profile uses the seccomp filter jaild already installs. The no-net profile installs its own filter, in place of that one, immediately before `fexecve`.

A catalog program row is `id`, binary, root, and an optional fourth field `yes` or `no`. Absent and `yes` are the net profile. `no` is the no-net profile.

**net** (the default). The jail jaild already builds: the package's own private and shared trees, and no other files except what the open panel hands in. Network is the host network namespace that jail already keeps.

**no net.** No file jail and no `pivot_root`. The process sees the user's files the way StyledEdit does. The network namespace stays the host's. An empty network namespace is not used: it would remove every abstract socket, including ports, `\0kanso/filetree`, the registrar, the jail client, and media, and the app could not open a window or read a file. Before `fexecve`, jaild installs a seccomp filter. `socket()` and `socketpair()` are allowed for `AF_UNIX` only. Any other address family returns `EAFNOSUPPORT`, so `connect()` to `1.1.1.1:443` fails. `io_uring_setup` returns `ENOSYS`. When the package ships a library, `/pkg` is mounted in a new mount namespace so that tmpfs is not the host's `/pkg`. The other files stay the user's.

## Deskbar

Activation inserts an `applications` row for an applet whose `(section, name)` is not in `applications.tab` and not already in the table. `origin` is the package name. The path is `/usr/bin/<Name>`. The signature and icon come from `BEOS:APP_SIG` and `BEOS:ICON` on that member. The menu is the next `FtSrv_DoApps` read.

`applets` stays the package's own list. The menu reads `applications`.

## Activation and uninstall

`kpac_activate` refuses a package whose exec path is already a regular file on ext4. The call returns `KPAC_ERR_META`, writes no row, and writes no blob. Image binaries stay the image binaries.

`kpac_deactivate` deletes the owned `files` rows, `package_files`, the manifest, `package_resolvables`, and `applets`, then unlinks a blob that no `files.blob_uuid` still names. It also deletes `applications` rows whose `origin` is the package name, and the `sandboxes` row whose id and package are this package. A row with `origin = system` stays. `binary_path` is cleared and `net` is set back to 0. Nothing under ext4 `/usr` is removed. `sandboxes.tab` is rewritten after commit.

A program that is already running keeps its memfd and its `/pkg` pages until it exits. Uninstall does not signal it. The next launch finds no VFS file and does not start.

## The helper is a service

`kanso-svc` starts `kpac-activate --helper` as root and restarts it when it exits (`restart_policy` `always`, `autostart` true, `run_as` root). It is a row in `services`, the same mechanism as `kanso_jaild`. It is not an Init unit, and `kanso-boot.sh` does not start it.

`Svc_Launch` execs `binary_path` with no arguments. The row's program is `/usr/lib/kanso/kpac-activate-helper`, which execs `/usr/bin/kpac-activate --helper`. The listener is still the abstract socket `\0kanso/kpac`.

## Proof

The launch test is a real Kanso Ports app, repackaged, with an icon and menus. Deskbar shows the menu entry and the icon, and the app runs through jaild under the profile its `net` field selects. `kpacprobe` is not that test.

## The signature check

The key id is the 19 bytes `kanso-packages-2026`. This change does not generate a key. The private key is not in the repository. The public key is the 32 raw bytes already at `config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/usr/share/kanso/keys/kanso-packages-2026.pub`, installed as `/usr/share/kanso/keys/kanso-packages-2026.pub`. SHA-256 of those bytes is `c59825f50abbdf927df612060c3786b28fd8b043627d2269076065c84424f5c1`. The `.pub.pem` beside it is the same key for people. The helper reads the raw file.

`kpac sign --key FILE ARCHIVE` reads a passphrase-protected PKCS#8 PEM private key through OpenSSL libcrypto (`EVP`). It does not run the `openssl` program. The passphrase is not an argument. The trailer key id is those 19 bytes.

The helper verifies `[0, signature_offset)` with the 32-byte public key. A missing `/usr/share/kanso/keys/kanso-packages-2026.pub` is status 11, the same as a file that is not exactly 32 bytes, an unsigned package, a well-formed trailer with a different key id, or a bad signature (`kpac-activate: signature required`) before `kpac_activate`. The only build that skips the check is CMake option `KPAC_TEST_UNSIGNED`, and the image build does not set it. Host tests pass a key path explicitly. A corrupt trailer stays `KPAC_ERR_FORMAT`. A signature that verifies sets `packages.trust` to `verified` after commit. Library activation still writes only `unsigned` or `present`. Status 11 is helper-only. The byte rules are the signature section of `docs/plan/KPAC.md`.

## Out of scope

Home scope. A package-manager window. Replacing the ext4 StyledEdit, Iceweasel, or Mail Hound binaries. A new cgroup policy.
