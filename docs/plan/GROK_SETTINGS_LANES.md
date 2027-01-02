# Grok lanes: every setting in the database, every control connected (V6)

The owner approved the Settings window on 2026-12-30. It is built: branch
`settings-ui`, commit `35799474`. What is left is moving every setting into
PostgreSQL and connecting the controls that are still greyed out.

This file says who does what, in which order, and when a lane is done. The
rules and the design of each step are in `GROK_SETTINGS_V6.md` (called "the
brief" here). Read it first. Where the two differ, this file wins.

## Rules for every lane

1. Start from `settings-ui`. It contains `net-once` and the R5.1 fixes since
   2026-12-31. Use one worktree per lane, never
   `~/kanso-wt/main`. Do not commit or push. The owner reviews first.
2. Never commit `src/haiku-upstream` or `src/linux-upstream`. In the
   `settings-ui` worktree they show as changed (type change). Leave them.
3. A lane delivers the row, the code that applies it, the import **and** the
   control. A row that no control changes, or a control that writes a file,
   is not done.
4. In `src/kanso/preferences/settings/`, change only the controls named in
   your lane. To connect one, remove its `blocked` function and fill in `get`
   and `set`. Slow calls go through `RunAside` or `kSlow`, never in the
   window's thread. Layout, wording and tab order are approved: ask before
   changing them.
5. If a write fails, the control shows the old value again and the status
   line says why. No control may look saved when it is not.
6. Import once: read the old file, write the rows, read them back, compare,
   and only then delete the file. On any doubt keep the file, log it and try
   again at the next start.
7. "No such row" and "database error" are different answers. On an error,
   keep what is running now and save nothing.
8. Panels never run as root. The service checks who is asking.
9. Report what you tested and what you did not. "Compiles" is not "tested".

## Where it stands (2026-12-31)

| Lane | State |
|---|---|
| L0 | Done, and part of `settings-ui`. |
| L1 | Started in `~/kanso-wt/lane-2-6`: tables, helper, class, and the move of `net_once`. Open: see below. |
| L2 | Only the signal order is done, in `lane-2-6`. |
| L3 | Done on `settings-lane-3`, tested in a VM. Addresses and DNS are `system/interface/<device>`. |
| L4 | Done on `settings-lane-3`, tested in a VM. The hardware clock stays in UTC and its control stays hidden. |
| L5, L6 | Written in `lane-2-6`. `lane26_test.sh` passes. Not run in a VM. |
| L7, L8 | Not started. |

`lane-2-6` is not committed and starts from an older `settings-ui`. Its changes
apply to the current one without conflicts. L2, L3, L4, L7b and L8 need its
tables and class, so they start after it has landed. L7a can start now.

Finish these in `lane-2-6` first:

1. Nothing builds or installs `kanso-settings`. Add it to `kanso.mk`,
   `kanso-dev.sh` and `kanso-stage.sh`, next to `kanso-accounts`. Without it
   the power profile and the Bluetooth pairings cannot be saved in an image.
2. `BondStore` does not follow rule 7. When the database cannot be read,
   `Load` falls back to the files, which the import has deleted. The pairings
   are then missing until the next start, and `SetDefaults` can write standard
   values over the saved ones. Refuse writes until a read works, as `gHold`
   does in `kanso-power.cpp`, and try the read again.
3. `SystemSettings::Run` writes to a pipe whose reader may already be gone,
   for example when the helper is missing. `kanso-power` ignores `SIGPIPE`.
   Make sure `bluetooth_server` cannot be ended by it, and open the pipes with
   `O_CLOEXEC`.
4. The old `settings` table: move `setup_complete` (`Setup.ailang`), and remove
   the table and its seed rows from `VFS_Schema.ailang`.
5. The comment in `TimePage.cpp` says the hardware clock waits for the
   `net-once` branch. That has landed, so L4 can decide it.

## Release

This is the core upgrade of V6. The owner decided on 2026-12-30 that the
release waits for all lanes, L7 included, even if that means Tuesday
2027-01-05. Do not skip an import or a test to make an earlier date. This
replaces "Order and stopping point" in the brief.

## Order

```
L0 net-once ──┬─> L2 network per account ──> L3 fixed IP and DNS
L1 tables ────┤
              ├─> L4 time and login keyboard ──> L8 permissions, leftovers
              ├─> L5 power profile
              └─> L6 Bluetooth
L7a inventory (now) ──> L7b app settings ──> L7c sound settings
```

- L7a only reads code. It can start now.
- L0 has landed, so L1 can now change `Accounts.ailang` and `kanso-stage.sh`.
- L2, L4, L5, L6 and L7b need L1.

Files that several lanes need. One lane at a time, in this order:

| File | Lanes |
|---|---|
| `init/Init.ailang` | L0, L2, L4, L8 |
| `init/Accounts.ailang` | L0, L1, L4, L8 |
| `scripts/kanso-boot.sh` | L0, L2 |
| `scripts/kanso-stage.sh` | L0, L1, then anyone, one line each |
| `servers/net_server/` | L0, L2, L3 |
| `preferences/settings/NetworkPage.cpp` | L2, L3 |
| `preferences/settings/UsersPage.cpp` | L8 |
| `preferences/settings/DevicesPage.cpp` | L4 (login layout), L6 (Bluetooth), L7b (touchpad, key map) |

## L0. `net-once` (landed)

Nothing to do. It is merged into the local `main` and into `settings-ui`.

Reviewed, fixed and booted in a VM on 2026-12-31 (R5 disk with these files,
nothing standing in for missing parts). No known blocker is left. Do not redo
it, and do not change `RaiseWired`.

`NetServer::RaiseWired` sets a wired card up when the network is allowed: at
sign-in, after an account switch, in the one-time window, when a card is
plugged in, and when the settings stop disabling it. It leaves alone a card
the user disabled, anything without a sysfs `device` entry (bridge, tunnel,
veth), and wireless cards, which `wpa_supplicant` sets up.

Worked in the VM:

- Nobody signed in: Kanso sends no packet and SSH does not answer.
- Sign-in: address, name server, internet and SSH within 6 seconds.
- Switch to a second account: links drop, then come back for the new one.
- Sign-out: SSH stops and no packet leaves the PC after it.
- Five wrong passwords: the right one is then refused until a restart.
- One-time window: a plain `ssh host command` holds it open past the limit.
  With nobody connecting it closes on time (limit cut to 45 s for the test).

Worked in a network namespace with a DHCP server: the development image stays
online across a switch and a sign-out, a card plugged in after sign-in comes
up, and a disabled card stays down.

Not tested: Wi-Fi on real hardware, a jailed caller, and whether commands
started over SSH are gone after sign-out.

`reboot` and `poweroff` work over SSH on the login screen, for root only, so a
remote update can restart the PC. Lock, sleep, switch and sign-out are refused
there.

## L1. Tables and helper (brief, step 1)

As in the brief: `settings_nodes`, `settings_fields`, the `secret` flag, row
security, `/usr/lib/kanso/kanso-settings` and `kanso::SystemSettings`.

`net-once` uses the `system` node `net_once/expiry` when `settings_nodes`
exists, and the old `settings` table otherwise. `lane-2-6` moves an old record.

Every other lane depends on the class, so publish its header first, even
before the helper works.

Done when: the brief's helper and `psql` tests pass, the old `settings` table
is gone, and an upgraded R5.1 disk does not show the first-run form.

## L2. Network per account (brief, step 2)

What `net-once` leaves open:

- `FollowSession` compares only "somebody" with "nobody". Changing from one
  account to another therefore changes nothing, and the second account gets
  the first one's connection. Compare the uid. On a change take everything
  down, then bring it up for the new account.
- It looks once a second. `mount_server` watches `active-uid` with inotify
  (`MountServerApp.cpp:570`). Do the same, so there is no second in which the
  next account is online on the last account's network.

Controls to connect, all in `NetworkPage.cpp`:

| Control | Now | Must do |
|---|---|---|
| Join, and join a hidden network | calls `WifiJoin` directly | `kMsgJoinNetwork` to `net_server` |
| Disconnect | one button | two actions: Disconnect (`kMsgLeaveNetwork`) and Forget (`kMsgRemovePersistentNetwork`) |
| Other accounts may use the administrator's networks | greyed out | see below |
| Other accounts can only use networks I approve | greyed out | the `system` node of the lock, off by default |

- The brief marks each network by itself ("Other accounts may use this
  network", ticked by default). The window has one checkbox for all of them.
  Build the mark per network in `net_server`. Put a checkbox for the selected
  network under the list, and let the existing checkbox set the default for
  new networks. The owner approved this on 2026-12-30.
- Joining from the Deskbar (`apps/networkstatus`) and from the old Network
  panel uses the same message.
- Fix the Wi-Fi signal order. `NetworkDevice.cpp:76` stores the reading
  without its minus sign, so a **larger** number is a **weaker** signal.
  `WirelessNetworkMenuItem.cpp:115` sorts the largest first, which puts the
  weakest network on top. Check `RadioView` for the same mistake. The bars in
  Settings (`bars_from_level`) already read it the right way.

Done when: the brief's tests for "nobody signed in", three accounts and the
lock pass, also with messages sent straight to `net_server`.

## L3. Fixed IP and DNS (brief, step 3)

- Connect "DNS" in `NetworkPage.cpp`: Automatic or Manual, up to three
  servers, optional search domain. It is there for Ethernet and Wi-Fi.
- The address controls call `SetInterfaceSettings`. Keep them and store the
  result as the interface's node.
- The page shows the name servers from `/etc/resolv.conf`. Keep that: it shows
  what is in use, which may differ from what is saved.
- Look first at how a change reaches running jails (`kanso-jaild`,
  `jail_fence`). That can be the largest part.

Done when: the brief's DNS tests pass, including a lease renewal and a browser
that was already running.

## L4. Time and login keyboard (brief, step 4, with two additions)

| Control | File | Must do |
|---|---|---|
| Time zone | `TimePage.cpp` | `Clk_SetZone` also saves the node |
| Login screen layout | `DevicesPage.cpp:444` | new `keymap` command in `kanso-accounts`, administrator only |
| Synchronize at boot, and the time servers | `TimePage.cpp` | addition 1 |
| Hardware clock set to | `TimePage.cpp:311` | addition 2 |

1. Network time sets the clock of the PC, but its settings are a file of one
   account (`networktime settings`). Make it a `system` node that the
   administrator changes. The network is off until sign-in, so it runs when
   the network first comes up, not at boot. The label "Synchronize at boot"
   is then wrong. It becomes "Synchronize when the network connects" (approved
   by the owner on 2026-12-30).
2. The hardware clock is always written in UTC (`Clk_SetRtc`). Save the choice
   in a `system` node. For "Local time", PID 1 corrects the system clock once
   at boot, before anything reads the time, and `Clk_SetRtc` writes local
   time. Linux has a call for this: the first `settimeofday` with only a time
   zone shifts the clock. The old panel's `RTC_time_settings` goes away.
   If this does not fit in V6, hide the control. Do not ship it greyed out.

Remove `write_login_keymap` and the `unlink` calls from `KeymapWindow.cpp`.

Done when: each value survives a reboot after its output file was deleted, and
an ordinary account is refused by the helper, not only by the window.

## L5. Power profile (brief, step 5)

A `system` node replaces `/data/kanso/power` in `kanso-power.cpp`. The Power
page and KansoTask keep calling `kanso-power`, so no control changes.

Done when: the profile chosen before a reboot is active after it, and the file
is gone.

## L6. Bluetooth (brief, step 6)

`BondStore.cpp` stores secret nodes instead of files in
`/var/lib/kanso-bluetooth`. Ask the owner first whether another session is
working in `servers/bluetooth`. Move the on/off and visible switches as well,
if the server keeps them in a file.

Done when: a paired keyboard still works at the login screen after the
upgrade.

## L7. Settings of an account (brief, step 7, and `SETTINGS.md`)

This is most of the sprawl: about 65 source files use the settings folder. The
apps keep their code; libkanso turns the path into a row.

**L7a. Inventory (no code).** Add a table to `SETTINGS.md`: program, file, how
it is read and written (`BFile`, `open`, `driver_settings`, attributes, rename),
whether another program watches it, and whether it is a setting at all. Start
with:

```
grep -rl B_USER_SETTINGS_DIRECTORY --include=*.cpp src/kanso
```

Leave out caches and running state (recent files, `RosterSettings`), and say
where they go instead.

**L7b. The libkanso layer.** As in `SETTINGS.md` S1 and S2, with the brief's
corrections. These are read by a server while it runs, so they need a change
notice from the start:

| Setting | Written by | Read by |
|---|---|---|
| Notifications (`system/notifications`) | `PersonalizationPage.cpp` | `notification_server`, which watches the file |
| Key map (`Key_map`) | `DevicesPage.cpp` | `input_server` |
| Mouse, keyboard, touchpad | `input_server`, touchpad panel | `input_server` |
| Fonts, colors, decorator | `app_server` | `app_server` |
| Deskbar, File Manager | their own processes, through `ShellSettings.h` | themselves |
| Screen mode | Screen panel | `app_server` |

The desktop picture is an attribute on the Desktop folder, not a settings
file. Say in the inventory whether it survives sign-out and a reboot today. If
it does, leave it where it is.

**L7c. Sound settings.** `/var/kanso/audio/<uid>` holds two kinds of file:

- Settings, which become nodes of the account: `volume`, `volumes`,
  `channels`, `sounds`, `override`.
- State of the running server, which moves to `/run/user/<uid>`: `sink`,
  `outputs`, `devices`, `ready`.

Writers and readers are in `kits/media/presenter`, `servers/media`,
`servers/bluetooth_audio`, `bin/desklink`, `preferences/media` and
`SoundPage.cpp`. The volume changes many times while a slider moves: save it
when it has been still for a second, not at each step.

Done when: `kanso-app-smoke.sh` passes for every app that saves settings, each
one keeps them across sign-out, and a second account sees none of them.

L7b sits under every app, so it needs its own full test run. It is part of V6:
the release waits for it.

## L8. Permissions and leftovers

- `/data/kanso/tools`, `dev` and `lan` hold one marker file per account. The
  rows become the truth, and the markers become output that PID 1 writes at
  boot from the rows. Only root may write either one. `kanso-jaild` and
  `jail_fence` keep reading the markers. If the database cannot be read, the
  permission is off.
- "Allow command-line tools" (`UsersPage.cpp:202`) says "Change it in Users".
  Make it open the password dialog and then call the same gate as the Users
  panel. The password goes over stdin, never in the arguments.
- `/etc/kanso/depot-channel` is read (`transaction.cpp:834`), but nothing in
  this repository writes it. Report what it is for. Do not build a control.
- `data/deskbar/categories`: remove the `SystemInfo` line, now that About
  this PC shows the same facts, and give `AboutSystem` the menu name
  "About this PC". Remove the `NightAndDay` line if no package provides it:
  this repository has no source for it.

## Every setting, and its lane

| Setting | Stored today | Lane |
|---|---|---|
| Setup finished | `settings` table | L1 |
| Wi-Fi networks and passwords | `/etc/wpa_supplicant/<if>.conf` | L2 |
| Kanso's own Wi-Fi list | `/etc/kanso/network/wireless_networks` | L2 |
| Sharing, and the administrator's lock | nowhere | L2 |
| IP address, mask, gateway | `/etc/kanso/network/interfaces` | L3 |
| DNS | nowhere | L3 |
| Time zone | `/etc/localtime`, `/etc/timezone` | L4 |
| Login keyboard layout | `/etc/kanso/keymap` | L4 |
| Network time | `networktime settings`, per account | L4 |
| Hardware clock | `RTC_time_settings`, no effect | L4 |
| Power profile | `/data/kanso/power` | L5 |
| Bluetooth pairings | `/var/lib/kanso-bluetooth` | L6 |
| App, desktop and input settings | `~/.config/kanso` | L7b |
| Sound settings | `/var/kanso/audio/<uid>` | L7c |
| Tools, dev mode, local network access | `/data/kanso/{tools,dev,lan}` | L8 |
| Printers | CUPS files | stays: CUPS rewrites its own files |
| Settings of Linux programs | their own files in the home folder | stays: files in the VFS |

## Not in these lanes

- The old panels stay in the image until their page in Settings is tested on
  real hardware. Claude removes them one by one after that.
- These buttons in Settings open an old panel on purpose for V6: Appearance,
  Backgrounds, File types, Data translations, Notifications per application,
  Screen, Keymap editor, Shortcuts, Bluetooth pairing, Printers, Joystick,
  Media, Sounds, Power status. Their settings still move, in L6 and L7.
- The one start with the network on is `net-once` (L0).

## Finished

All of this, on a PC upgraded from R5.1 and on a clean install:

- `grep -n "Not available yet" src/kanso/preferences/settings/*.cpp` finds
  nothing.
- Every value changed in every tab of Settings is the same after sign-out,
  and after a reboot.
- With every output file deleted before the reboot, the result is the same.
- A second account sees its own values, and none of the first one's.
- `bash scripts/shim_audit.sh` reports 0 unregistered findings.
