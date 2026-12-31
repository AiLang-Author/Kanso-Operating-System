# Grok brief: settings live in the database (V6)

Base: `8ef060a2`. Work in `~/kanso-wt/settings-v6`, not in
`~/kanso-wt/main`: release builds read their scripts and config from
there. Do not commit or push; the owner reviews first.

## The rules (owner, 2026-12-30)

1. A setting is a row in PostgreSQL. A file that a Linux program needs
   (`wpa_supplicant.conf`, `/etc/localtime`) is **output**: Kanso writes it
   from the row. After the one-time import, deleting such a file and
   rebooting loses nothing.
2. **No network before sign-in.** Nobody signed in means every interface
   except loopback is down, wired ones too.
3. **Settings belong to an account.** What the administrator approves can
   be used by the accounts below. Nothing a lower account saves reaches the
   administrator or another account.
4. **No panel runs as root.** A panel runs as the signed-in account and
   asks PID 1 or a service, which checks who is asking.
5. Nobody is shown a saved password, and no service returns one.
6. An account may join networks of its own, unless the administrator has
   turned that off for the PC.

## What is there today (checked in the code)

| Setting | Where it is | Notes |
|---|---|---|
| Setup finished | `settings` row `system/setup_complete` | The only row anything reads |
| Wi-Fi networks | `/etc/wpa_supplicant/<if>.conf`, 0600 | The real store. Written by `SAVE_CONFIG` in `NetworkDevice.cpp` |
| Kanso's own Wi-Fi list | `/etc/kanso/network/wireless_networks` | No shipped program adds to it: `AddPersistentNetwork` has no caller |
| Fixed IP, mask, gateway | `/etc/kanso/network/interfaces` | The Network panel has the fields, for IPv4 and IPv6 |
| Fixed DNS | nowhere | The panel has no field for it |
| Time zone | `/etc/localtime`, `/etc/timezone` | Written by `kanso-accounts zone` |
| Login keyboard layout | `/etc/kanso/keymap` | See bug 1 |
| Power profile | `/data/kanso/power` | `kanso-power.cpp` |
| Bluetooth pairings | `/var/lib/kanso-bluetooth` | `BondStore.cpp`, link keys |
| An account's app settings | files under `/users/<name>/.config/kanso` | In the VFS, so owned and catalogued, but not rows |

Bugs found on the way. Fix them as part of the step named:

1. The Keymap panel runs as the signed-in account and writes
   `/etc/kanso/keymap` directly (`KeymapWindow.cpp:859`). An account that
   is not root cannot, and the panel says nothing. (Step 4)
2. `kMsgGetPersistentNetwork` returns the saved password to any login
   account outside a jail. (Step 2)
3. `wireless_networks` would be created with `BFile`'s default mode, which
   is 0644 under the usual umask, with passwords in it. (Step 2)
4. Wi-Fi networks are saved per interface name, so a different Wi-Fi
   adapter starts with none. (Step 2)
5. Joining from the Network panel or the Deskbar talks to wpa_supplicant's
   socket directly. That socket is for the `admin` group, so other accounts
   cannot join. (Step 2)
6. The network is only partly off before sign-in. `net_server` starts after
   the first sign-in, because the login screen runs before the service
   daemon does. But `kanso-boot.sh` already sets the first network card up
   (`Init_Bringup` does it for `eth0`) and starts dropbear, so the kernel can
   give the card an IPv6 address by itself. And after a sign-out
   `net_server` keeps running, so the PC stays online. Read in the code, not
   tested. (Step 2)
7. `net_server` accepts interface changes from any login account, including
   one whose session is frozen (`PeerAllowed`). (Steps 2 and 3)

## Step 1. The tables and the helper

One store for machine and account settings: `settings_nodes` and
`settings_fields` from SET-001, plus `secret BOOLEAN NOT NULL DEFAULT false`
on the node. `owner_role` is the account, or `system`.

- Row security for `app_user`: read own nodes and `system` nodes, never a
  secret one; write own nodes that are not secret. Fields follow their
  node. `ailang_system_role` has everything.
- `GRANT SELECT ON ALL TABLES` covers new tables. Enable row security in
  the same step that creates them.
- `setup_complete` moves to a `system` node. Until it is there, read the old
  row: the first-run form must not come back on an upgraded PC.
- Then drop the old `settings` table, its policy `settings_app` (it trusts
  `app.current_app`, which the client sets) and its unused seed rows.

New program `/usr/lib/kanso/kanso-settings`, AILang, next to
`Accounts.ailang` and connecting as `Acct_System` does. The root services
use it through one C++ class, `kanso::SystemSettings`.

- Verbs `get`, `put`, `del`, `list`. The request comes on stdin, never in
  the arguments: arguments show in `/proc` and values can be passwords.
- Values up to 16 KB, sent with a length. Query parameters only.
- It exits with an error unless its uid is 0. It has no socket. Each
  service keeps its own check on who may ask.
- Three distinct results: value, no such row, database error. A caller must
  never take an error for "no such row".
- Removing an account removes its nodes.

Install it in `scripts/kanso-stage.sh` beside `kanso-accounts`.

## Step 2. The network belongs to the signed-in account

**Off until sign-in.**

- `net_server` follows `/run/kanso/active-uid`, as `mount_server` does.
  Empty, missing or unreadable means nobody: set every interface except
  loopback down, stop DHCP and the supplicants, clear the resolver. An
  interface that appears while nobody is signed in stays down. This
  includes a phone's internet over Bluetooth.
- Remove the `link set up` for network cards from `kanso-boot.sh` and
  `Init_Bringup`. Check what the wait for a card (up to 15 s),
  `kanso-showip.sh` and `kanso-hwreport.sh` still need. Down matters, not
  only "no DHCP": the kernel configures IPv6 by itself on a link that is up.
- Sign-in brings the network up for that account. Sign-out takes it down.
- Switch user: take everything down, forget the first account's networks
  and leases, then bring it up for the second. Two accounts never share a
  live connection.
- The lock screen keeps the network of the account that locked it.
- `net_server` accepts changes only from root or the account on the screen.

**SSH follows from this.** A PC cannot be reached over SSH after a reboot
until somebody signs in. The owner confirmed this on 2026-12-30. The QEMU development image, which has no
`/etc/kanso/ssh-mode`, keeps its network at boot so the test loop works.
Release images get no such exception. Print one console line in the
development image that says so.

**Wi-Fi networks.**

- One secret node per network: `owner_role` the account that joined, `app`
  `wifi`, `name` the SSID in hex (an SSID is bytes, not text). It holds the
  SSID, password and key management. No interface name.
- A network the administrator joins is handed down: every account can
  connect with it. They cannot see its password, change it or forget it.
  The administrator can untick "Other accounts may use this network" to
  keep one private. It is ticked by default. A ticked network is "marked"
  or "approved" below.
- An account may use its own networks plus the marked ones. Its own wins
  when both have the same SSID.
- `net_server` writes `/run/kanso/wpa/<if>.conf` (0600, folder 0700) for the
  account on the screen, with `update_config=0`, and deletes it at sign-out.
- Joining goes through `net_server` (`kMsgJoinNetwork`). Change
  `WifiJoin.cpp:148` and `InterfaceView.cpp:233` and `:254`. It takes the
  owner from the peer's uid, never from the message, and saves after the
  join succeeded. "Disconnect" and "Forget" become two actions. Remove both
  `SAVE_CONFIG` calls: they fail with `update_config=0`.
- Other accounts may join new networks without asking the administrator.
  Those are saved for that account only. The lock below turns this off.
- A join waits up to 12 seconds. Do not hold `fLock` while waiting.
- `kMsgGetPersistentNetwork` stops returning `password`. The saved-network
  messages use the nodes, and `wireless_networks` goes away.
- Import: networks in `/etc/wpa_supplicant/<if>.conf` become the
  administrator's, marked for other accounts, because every account uses
  them today. Read them back, and only then delete the file. If a network
  has a field the importer does not know, or a write fails, keep the file,
  import nothing from it, log it and try again at the next start. Never
  delete somebody's only copy.
- If the database cannot be read, keep the current connection as it is and
  save nothing.

**The administrator's lock.**

One `system` node, one checkbox in the Network panel: "Other accounts can
only use networks I approve". Off by default. Two cases it must serve: a
company laptop that stays on the company's networks, and a parent who keeps
a child's laptop on the home Wi-Fi.

- On: other accounts connect only to networks the administrator marked.
  They cannot join a new one. The administrator is not limited.
- Their own saved networks are kept but not used, and work again when the
  lock is turned off.
- It takes effect at once: a connection that is no longer allowed drops.
- It covers every way online, or it is no lock: Wi-Fi, a phone over USB or
  Bluetooth, and network adapters plugged in later. When the administrator
  turns it on, the wired ports of the PC count as approved. Any other
  adapter or phone needs the administrator's approval first.
- `net_server` enforces it, from the peer's uid and the account on the
  screen. The panel only shows it: joining is greyed out with the line "The
  administrator chose the networks for this PC".
- If the setting cannot be read, treat it as on.
- An approved network is recognized by its name and password. Marking an
  open network shows a warning: anybody can set up one with that name.
- Known limit, for the documentation: a person who knows the home Wi-Fi
  password can make a phone hotspot with the same name and password.

## Step 3. Fixed IP address and DNS

Machine-wide `system` node per interface, changed only by the
administrator. `net_server` checks that, not only the panel.

- The address fields exist. Test them on a network with no DHCP server.
- Add DNS to each interface in the Network panel: "Automatic" or "Use these
  servers", up to three (glibc reads no more), IPv4 or IPv6, and an optional
  search domain. DNS can be fixed while the address comes from DHCP.
- `WriteResolver` uses the fixed servers instead of the DHCP ones for that
  interface. DHCP renewal must not bring the old ones back.
- A fixed address with automatic DNS has no name servers. The panel says so
  before it applies.
- Refuse text that is not an address, with a message at the field.
- `kanso-jaild` copies `resolv.conf` into each jail and `jail_fence` opens
  the way to the servers in it. A change must reach running jails, or the
  browser keeps the old servers. Check this first; it can be the largest
  part of the step.
- Import `/etc/kanso/network/interfaces`. It stays as output while the
  panel reads it.

## Step 4. Time zone and login keyboard

- `system` node for the time zone: `Clk_SetZone` also writes it. PID 1 sets
  `/etc/localtime` and `/etc/timezone` from it at boot when they differ.
- Keymap panel: it runs as the signed-in account. For the login screen's
  layout it sends a new `keymap` command to `kanso-accounts`, which accepts
  it from the administrator's account only and checks the name against
  `names.txt`. The panel shows an error when that fails. Any account changes
  its own desktop layout without it. Remove `write_login_keymap` and the
  `unlink` calls.
- The login screen's own chooser saves the node too. `/etc/kanso/keymap`
  stays as output because `input_server` reads it.

## Step 5. Power profile

A `system` node replaces `/data/kanso/power`, with the same import.

## Step 6. Bluetooth

One secret node per device with the text `BondStore::Put` writes now. The
import follows the Wi-Fi rules. Pairings stay machine-wide for now: a
Bluetooth keyboard has to work at the login screen. Check first that no
other session is changing `servers/bluetooth`.

## Step 7. App settings of an account

SET-001 phases S1 and S2: libkanso turns a path under the settings folder
into a node, so the apps keep their code. Additions to that design:

- Today's path is `/users/<name>/.config/kanso`, not the one in SET-001.
- First list every way the settings are reached: `BFile`, plain `open`,
  `driver_settings`, attributes, renames (save to a new file, then rename)
  and node monitoring. Each needs an answer before code is written. Mouse,
  keyboard, screen and Deskbar settings are read by servers while they run,
  so change notices (S3) may be needed at once.
- Import an account's files at its next sign-in. Keep them until the nodes
  read back the same.
- Programs that are not Kanso programs keep their files in the VFS home.
- Done when every app that saves settings keeps them across sign-out in
  `kanso-app-smoke.sh`.

This sits under every app, so it is a separate change with its own test
run. It does not hold up steps 1 to 6.

## After V6: one start with the network on

An administrator who is at a PC, or connected to it over SSH, can arm **one**
restart that comes up with the network and SSH on and nobody signed in. It
is for updating a PC remotely. Not part of the V6 goal; build it when steps
1 and 2 are proven.

- It can be armed while another account is signed in. It asks for the
  administrator's name and password, checked by PID 1. Being the account on
  the screen is not enough.
- Arming writes a `system` node. PID 1 deletes it, and checks that it is
  gone, **before** it brings the network up. A crash or a power cut cannot
  give a second start. If the delete fails, the network stays off.
- It lapses if the PC is not restarted within a set time (proposed: 1 hour),
  and the network goes off again if no administrator connects within a set
  time after the start (proposed: 30 minutes).
- That start uses the administrator's marked networks only. SSH accepts keys
  only, never a password. No desktop session starts.
- An update that needs a second restart arms it again over SSH.
- The login screen says "Network is on for the administrator", with a button
  to turn it off. Somebody signing in ends it: the normal rules apply. An
  administrator's running SSH session is warned first.
- Arming, use and expiry are logged.
- Two things are missing today. `net_server` has to be able to start before
  the login screen, which now blocks the boot in PID 1. And release images
  start SSH only when a key was put in at build time, so an administrator
  needs a place in the GUI to add a key.

## Tests

- Helper: get, put, list, del; quotes, backslashes, newlines and 16 KB
  values; refused for uid 1000; a stopped database gives an error.
- As an ordinary account through `psql`: other accounts' nodes and all
  secret nodes are invisible; writing a `system` node is refused.
- Nobody signed in: `ip link` shows only loopback up, and a packet capture
  on the host sees nothing from the guest. Repeat after sign-out and with a
  USB network card plugged in at the login screen.
- `net_server` killed while nobody is signed in: still down after restart.
- Three accounts, with `kanso-wifi-sim`. Administrator joins A: the
  second account connects with it. Unticked: it cannot. Second account
  joins B: neither the administrator nor the third account sees or uses B.
  Switch user with both signed in: each gets only its own networks.
- Lock on, as another account: a marked network connects; an own saved
  network, a new network, a USB phone, a Bluetooth phone and a new USB
  network card do not, also with messages sent straight to `net_server`.
  Turned on while that account is on its own network: it drops. Turned off:
  the own network works again. A fresh install has it off.
- Wrong password leaves no node. SSIDs with quotes and non-ASCII.
- DNS: fixed servers with DHCP address, across a lease renewal, a reboot
  and inside a running browser jail; fixed address with no DHCP server.
- Upgrade from an R5.1 disk with a saved network, a fixed IP, a time zone
  and a power profile: all four still work after sign-in, and the first-run
  form does not appear.
- Rule 1: delete every output file, reboot, everything comes back.
- Clean install: first-run setup appears once.

## Order and stopping point

Steps 1 and 2 are the release goal, then 3 and 4. Steps 5 and 6 are small.
Step 7 goes last and ships only when its own test run passes. Steps 1 and 2
do not ship without the upgrade test.

## Later

- CUPS queues: CUPS owns that format and rewrites it.
- `/data/kanso/dev`, `tools` and `lan`: permissions that `kanso-jaild`
  reads. They belong with the account row.
- `/var/kanso/audio/<uid>`.
- Fixed IP and DNS per Wi-Fi network instead of per interface.
