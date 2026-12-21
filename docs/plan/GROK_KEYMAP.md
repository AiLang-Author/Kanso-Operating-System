# GROK_KEYMAP — Keyboard layout support

GitHub issue: #6

## Problem

The login screen and the desktop hardcode a US QWERTY keyboard layout.
A person in France, Germany, or anywhere else with a non-US keyboard
cannot type their password at the login screen. The desktop apps receive
wrong characters too. This is the first real bug report from a beta
tester.

### Chicken-and-egg

The login screen runs before app_server. It is a PID 1 child that draws
directly to the framebuffer with AILang code. It cannot use preflets or
BWindows. On first boot there is no saved preference. The kernel cannot
help: we are in KD_GRAPHICS mode, so the console keymap (`loadkeys`) is
off and evdev delivers raw scancodes. Every graphical Linux system handles
keymaps in userspace for the same reason.

## Current code

### Login screen (`src/kanso/init/ScreenKeys.ailang`)

`Keys_Init` builds two 128-byte tables (`t` for normal, `s` for shift)
mapping Linux evdev scancodes to ASCII. The table is US QWERTY only.
`Keys_Map` looks up a scancode and returns the character. `Keys_On`
handles shift (codes 42, 54), caps lock (58), and special keys (esc,
tab, enter, backspace). `Keys_Poll` reads all open keyboards via
`/dev/input/event*`, filtering for devices that report KEY_A.

The login screen already has mouse click handling (hit-test regions,
arm/release for buttons). See `Login_Edit` in
`src/kanso/init/LoginScreen.ailang` lines 1333–1401.

### Desktop (`src/kanso/servers/input_server/`)

`EvdevKeymap.cpp` loads a compiled binary keymap into `BKeymap`. Today it
loads `kUsInternationalKeymap` from `UsKeymap.cpp` (a baked-in blob of
`data/keymaps/US-International.keymap`).

`InputServer.cpp:_LoadKeymap` (line 251) reads `B_USER_SETTINGS_DIRECTORY
/Key_map` on startup. If the file exists, it overrides the built-in. The
Keymap preflet writes to that same path.

`BKeymap` (the kit class) can load from a `BDataIO` (file or memory). It
handles normal, shift, caps, option, dead keys — the full Haiku keymap
format.

### Keymap data

Haiku upstream ships 69 text-format keymaps in
`src/haiku-upstream/src/data/keymaps/` (1.3 MB total, ~17 KB each). The
text format has a header comment, then `Key 0xNN = <normal> <shift>
<control> <option> ...` lines. `src/haiku-upstream/src/bin/keymap/`
compiles text to the binary format `BKeymap` reads.

### Keymap preflet

Already ported: `src/kanso/preferences/keymap/`. It is a BWindow
application that lists installed keymaps, lets the user pick one, shows a
visual keyboard preview, and writes `Key_map` to settings.

## What to build

### A. Compile and ship the keymap data files

1. Port or reuse the `keymap` CLI tool from
   `src/haiku-upstream/src/bin/keymap/` into `src/kanso/tools/keymap/`.
   It compiles text `.keymap` → binary `.keymap` and can also load/set
   the system keymap.

2. Add a build step (CMake custom command or a script) that compiles
   all 69 text keymaps from `src/haiku-upstream/src/data/keymaps/` to
   binary and installs them to `/usr/share/kanso/Keymaps/` on the target.

3. Ship a short names file at `/usr/share/kanso/Keymaps/names.txt`:
   ```
   US	US.keymap
   FR	French.keymap
   DE	German.keymap
   UK	United-Kingdom.keymap
   ES	Spanish.keymap
   PT	Portuguese.keymap
   IT	Italian.keymap
   SE	Swedish.keymap
   NO	Norwegian.keymap
   DK	Danish.keymap
   NL	Dutch.keymap
   CH-FR	Swiss-French.keymap
   CH-DE	Swiss-German.keymap
   BE	Belgian (point).keymap
   BR	Brazilian (ABNT2).keymap
   JP	Japanese.keymap
   RU	Russian.keymap
   PL	Polish.keymap
   CZ	Czech.keymap
   ```
   The first column is the label shown on the login screen (keep it
   short — it has to fit in a small rectangle). List the most common
   layouts first; US is the default. Every shipped keymap can appear,
   but the first ~20 matter most for the picker.

### B. Login screen keymap picker (mouse-clickable)

Add to `ScreenKeys.ailang`:

1. `Keys_LoadBinary(path)`: read a compiled `.keymap` file from disk
   into the existing `Keys.table` / `Keys.stable` arrays. The binary
   format is what `BKeymap::SetTo` reads: a `key_map` struct (big-endian
   uint32 fields) followed by a `chars` blob. For the login screen we
   only need the Normal and Shift columns (columns 0 and 1 of each key
   entry). Map Haiku key codes 0x00–0x7F to Linux evdev scancodes using
   the fixed table in `src/haiku-upstream/src/add-ons/input_server/devices/keyboard/Keymap.cpp`
   (Haiku key → AT scancode → Linux evdev code). Only ASCII bytes from
   the chars table need handling — the login screen's `Login_Type`
   already filters to 32–126.

2. `Keys_LoadNames(path)`: read `names.txt` into an array of (label,
   filename) pairs.

Add to `LoginScreen.ailang`:

3. A clickable region in the top-right corner of the login screen showing
   the current layout abbreviation (e.g. "US"). The region is a filled
   rectangle with the label text, same style as the Sign In button.

4. Clicking the region shows a vertical list of layout labels below it
   (like a dropdown). Each label is a clickable hit region. Clicking one:
   - Calls `Keys_LoadBinary` with the full path.
   - Updates the displayed label.
   - Saves the choice to `/etc/kanso/keymap` (one line: the filename,
     e.g. `French.keymap`).
   - Closes the dropdown.

5. On startup (`Login_Edit`), read `/etc/kanso/keymap`. If it names a
   file that exists in `/usr/share/kanso/Keymaps/`, load it. Otherwise
   default to US. This means the second boot remembers the choice.

The dropdown needs: an array of rectangles (one per visible entry), a
scroll offset if there are more than fit on screen, and hit-test logic
(the login screen already has hit-test; see `Login_Hit` / `Login_Fire`).

### C. Desktop: load the saved keymap

In `EvdevKeymap.cpp`, change `EvdevKeymapLoad`:

1. Try to read `/etc/kanso/keymap`. If it names a file, open
   `/usr/share/kanso/Keymaps/<name>` and load it into `state->map` via
   `BKeymap::SetTo`.
2. If that fails, fall back to `kUsInternationalKeymap` as today.
3. `InputServer::_LoadKeymap` already reads `B_USER_SETTINGS_DIRECTORY
   /Key_map` and overrides. If the user changes the layout in the Keymap
   preflet, the preflet writes `Key_map` and input_server reloads. That
   path stays as-is.

The only new code is the fallback: when no per-user `Key_map` exists,
read the system-wide `/etc/kanso/keymap` choice instead of the baked-in
US blob.

### D. Keymap preflet: write to `/etc/kanso/keymap` too

When the user changes the keymap in the preflet, also write the filename
to `/etc/kanso/keymap` so the login screen picks it up on next boot.
This is one `fopen` + `fprintf` + `fclose`. The preflet runs as the
session user; `/etc/kanso/keymap` needs mode 0644 and should be writable
by admin (root). If the write fails (non-admin user), skip silently —
the per-user `Key_map` still works for the desktop.

## Haiku key code → Linux evdev scancode

The critical mapping. Haiku keymaps are indexed by Haiku's own key
numbering (0x00–0x7F). Evdev uses Linux scan codes. The translation
table is in `src/haiku-upstream/src/add-ons/input_server/devices/keyboard/Keymap.cpp`
(the `fATKeycode` / `fUSBKeycode` arrays). For the login screen's
simple ASCII needs:

| Haiku key | Evdev code | Character (US) |
|-----------|-----------|----------------|
| 0x11      | 41        | ` |
| 0x12      | 2         | 1 |
| ...       | ...       | ... |
| 0x27      | 16        | q |
| 0x28      | 17        | w |
| ...       | ...       | ... |

Build the full 128-entry table once. It is static and small.

## Test plan

1. Build and install the binary keymaps. Verify
   `/usr/share/kanso/Keymaps/French.keymap` exists and is a valid binary
   keymap (round-trip: compile → load with `BKeymap::SetTo` → check a
   known key).

2. Boot the QEMU dev image. The login screen shows "US" in the
   top-right. Click it. The dropdown lists FR, DE, UK, etc. Click FR.
   Type `a` — the login screen should show `q` (AZERTY). Type `q` — it
   should show `a`. Type the password with the French layout active.
   Log in successfully.

3. Reboot the QEMU dev image. The login screen should show "FR" and use
   the French layout without clicking anything (the choice persisted).

4. After login, open Terminal and check that typing matches the French
   layout (input_server loaded the system keymap).

5. Open the Keymap preflet, switch to German. Verify Terminal now types
   German. Reboot. The login screen should show "DE".

6. Delete `/etc/kanso/keymap`. Reboot. The login screen should fall back
   to "US".

## Do not

- Do not change the keymap binary format. Use Haiku's format as-is.
- Do not add dead-key or compose support to the login screen. ASCII is
  enough there. Dead keys work on the desktop via `BKeymap`.
- Do not add a language selector. This is keyboard layout only.
- Do not change `LoginScreen.ailang`'s framebuffer drawing — reuse the
  existing rectangle/text drawing functions.
- Do not sign or publish packages. Do not build images.
- Do not force-push.
