# SET-001: Settings live in the database

Every setting is a database row. No app writes a settings file. An app
reaches its settings over the file service socket (`\0kanso/filetree`),
and PID 1 reads and writes the rows. libkanso never opens postgres.

## Why

- **One place.** Settings are rows, not files spread over
  `~/.config`, `/etc` and the settings folders. You can list, back up,
  reset or move an account's settings with one query.
- **They survive.** Today a session's `HOME` is `/users/<name>`, which
  exists only in the VFS, so every app's settings write fails and the
  settings are gone at the next sign-in (MULTIUSER_STATUS.md).
- **Per-account isolation.** Row security already separates accounts.
  Switch user cannot show one account's settings to another.
- **Armor later.** Rows can carry a tamper check and, after VFS
  Phase 3, encryption with pgcrypto. Files on a disk cannot.

## What exists today

- 64 source files find `B_USER_SETTINGS_DIRECTORY`. 37 of them save a
  flattened `BMessage`. A few write raw structs or text, and 3 read
  `driver_settings` text.
- `find_directory` maps the user settings folder to
  `$XDG_CONFIG_HOME/kanso` (FILESYSTEM_LAYOUT.md).
- The VFS schema has a `settings` table:
  `(app_id, key, value TEXT)`. It has no owner column, so all accounts
  share one row per key. Its policy trusts `app.current_app`, a value
  the client sets itself. PID 1 uses it for `system/setup_complete`.
  This design replaces both the table and the policy.

## The model

A settings file becomes a **settings node**: a name under an app,
owned by an account.

```
settings_nodes  (id, owner_role, app, name, kind, updated_at)
settings_fields (node_id, field, idx, type, value BYTEA)
```

- `owner_role` is the account, or `system` for machine-wide settings.
- `app` is the first folder of the path under the settings folder
  (`deskbar` in `deskbar/settings`). `name` is the rest of the path.
- `kind` is `message` or `raw`.
- A **message** node stores one row per field value. `field` is the
  BMessage field name, `idx` its index in that field, and `type` the
  `B_*_TYPE` code. A nested message is one row of `B_MESSAGE_TYPE`
  holding its flattened bytes.
- A **raw** node stores its bytes in one row with an empty field name.
  This covers structs, text and `driver_settings`.
- Attributes written on a settings file are fields with the `attr:`
  prefix.

Row security: `owner_role` must match the session's role, as for
`files`. `system` rows are readable by every account and writable only
through the admin path, as account changes are. Per-app isolation
within one account waits for sandboxes (`capabilities`). A process
already runs as its account and can read that account's files.

## The access path

Apps keep their code. libkanso does the conversion.

1. `find_directory(B_USER_SETTINGS_DIRECTORY)` returns
   `/users/<name>/config/settings`. libkanso treats every path under it
   as a settings path, and `/etc/kanso` paths as `system` settings.
2. Opening a settings path for reading asks PID 1 for the node's rows.
   libkanso builds the `BMessage`, flattens it into a memory buffer, and
   reads come from that buffer. A raw node returns its bytes. A missing
   node is `B_ENTRY_NOT_FOUND`, the same as a missing file, so the
   app's defaults apply.
3. Writes go to the buffer. On close, libkanso unflattens it. If it
   parses as a `BMessage`, its fields are sent as rows. Otherwise the
   bytes are sent as one raw row. PID 1 replaces the node's rows in one
   transaction, so a crash mid-save never leaves half a setting.
4. Making folders under the settings path succeeds without a row.
   Listing returns the node names. Unlinking deletes the node.

New file service operations:

```
SETGET  scope app name             -> NODE kind n / FIELD ... / END
SETPUT  scope app name kind n      -> OK      (n field records follow)
SETLIST scope app                  -> NAME name / END
SETDEL  scope app name             -> OK
```

`scope` is `user` or `system`. The role comes from the connection, as
for every other operation; the client never names an account.

Code lives in one place per side: `fs/settings_node.cpp` in libkanso
(buffer, flatten, unflatten) and `FileTreeSettings.ailang` in Init
(the four operations). One function per operation.

## Wi-Fi networks

net_server alone reads and writes them, through `kanso-settings`. Programs
ask net_server. It knows which account asks and which one is at the screen.

- `<account>/wifi/<name in hex>`: one secret node per saved network, with
  the password, whether other accounts may use it, and when it was last
  chosen. The network chosen last is tried first.
- `system/wifi/share_new`: are the administrator's new networks shared?
- `system/wifi/lock`: may other accounts only use what the administrator
  shares, and which plugged-in adapters are approved?
- The table `wifi_seen`: the networks each adapter saw last, one row per
  station, with name, channel, signal and security. Every full look
  replaces the list. Only the system role reads it.

wpa_supplicant gets its networks in `/run/kanso/wpa`, in memory, for root
only, and never writes them. At a change of account it stops before
anything else, so the next account is never on the last one's network. The
new one looks at the channels from `wifi_seen` first and connects in about
a second. The full look at every channel follows in the background, and a
join cancels it.

Files of an older Kanso in `/etc/wpa_supplicant` move to the administrator,
shared, at the first start.

Known limits: another access point with the same name and password counts
as the same network. An open network can be imitated by anybody.

## Addresses, DNS and the clock

Rows of the PC (owner `system`). The files are written from them, and a
deleted file comes back.

| Row | Output | Who writes it |
|---|---|---|
| `interface/<device>` | `/etc/kanso/network/interfaces`, `resolv.conf` | `net_server` |
| `clock/network` | nothing | `net_server`, which also sets the clock |
| `clock/zone` | `/etc/localtime`, `/etc/timezone` | `kanso-accounts zone` |
| `keyboard/login_layout` | `/etc/kanso/keymap` | `kanso-accounts keymap` |

- Only the administrator may change them, and the service checks that. Only
  root may tell `net_server` about a DHCP lease.
- Name servers set by hand win over the ones a lease brings.
- `resolv.conf` is written in place, never renamed: each jail has that very
  file mounted read-only. After a change `net_server` runs `kanso-jaild
  --fence`, which loads the fence of the running jails again.
- PID 1 restores the zone and the login layout before the login screen
  (`Row_Restore`). The login screen has no database: a layout picked there is
  in the file, and `/etc/kanso/keymap.picked` says that the file is newer.
- Network time runs once after the network connects, then at the next
  connection when six hours have passed. Time servers of an older Kanso move
  from the administrator's `networktime settings`.

## Apps that are not Kanso apps

Firefox, MailHound and command-line tools write their own config
files under `XDG_CONFIG_HOME`. Those stay files, but files in the VFS
home: rows in `files`, not on the disk. They get row security and
backup but not per-field rows. Session setup sets `XDG_CONFIG_HOME`
to the VFS home so nothing lands on the rootfs.

## Change notices

A few apps watch their settings file for changes. A settings node has
no inotify watch. PID 1 sends a node-monitor message to the session
when it writes a node. This is phase S3. Until then a settings change
made by another program shows at the app's next launch.

## Tamper armor

Phase S4, after VFS Phase 3 provides keys. Each node gets a MAC over
its rows, made with a key only PID 1 holds. A row edited directly in
the database fails the check, and the app sees its defaults with a
warning in the log. Encryption of `value` with pgcrypto uses the same
keys. Until then the column layout leaves room for it: a nullable
`mac BYTEA` on `settings_nodes`. Nothing reads it before S4.

## Phases

- **S1. Rows and operations.** New tables and policies; the old
  `settings` table's `system` keys move to `system` nodes. The four
  operations in Init. Tests next to `VfsSessionTest`, over the socket.
- **S2. libkanso routing.** Settings paths open as settings nodes.
  Deskbar's position survives a sign-out: that is the acceptance test.
  Then `kanso-app-smoke.sh` over every app that saves settings.
- **S3. Notices and tools.** Node-monitor messages on write. A
  `kanso-settings` command: list, show, reset an app, export an
  account.
- **S4. Armor.** MAC and pgcrypto, after VFS Phase 3.

## Open decisions

- Whether a Preferences panel shows raw settings for apps that have no
  panel of their own (S3).
- Whether `system` settings changes need the admin password each time
  or once per session.
