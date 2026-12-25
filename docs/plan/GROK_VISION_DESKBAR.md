# Vision IRC + Deskbar menu overflow

Two independent items. Do them in order.

## A. Package Vision as a kpac app

Vision is an IRC client, fully ported in `~/Kanso-App-Store/Internet-Networking/vision/`.
It has a CMakeLists.txt and builds against the Kanso kits. It is not in the
base image and not in the App Store. Ship it as a kpac package.

1. Build Vision with the Buildroot cross toolchain (same as the other
   Kanso-Ports apps). The CMakeLists.txt is already set up.
2. Stage as a kpac archive: launcher at `/usr/bin/Vision`, module at
   `/usr/lib/kanso/apps/Vision.so`, Deskbar menu link at
   `/usr/share/kanso/deskbar/menu/Applications/Vision`.
3. Write a `.kpac.json` sidecar: name `vision`, version `1.0.0`,
   summary "IRC client", category "Internet & Networking",
   depends on `kanso_base >= 2026.4`.
4. Verify: `readelf -d` on the launcher shows
   `RUNPATH: [/usr/lib/kanso/apps]` (the INSTALL_RPATH fix from
   `d8fe25c9` must be in the build tree).
5. Place the unsigned archive in `/home/bob/kanso-kpac-out/vision/`.
   The owner signs. Do not publish.

It needs network access (not jailed). Add it to the KANSO_PACKAGE_NET_YES
list if it isn't already (it is — CMakeLists.txt line 170).

## B. Deskbar menu overflow

**Bug:** the Applications submenu in Deskbar lists all entries in a single
vertical column. On a 1280×800 display, 33 entries fill the screen.
Adding more apps pushes entries below the bottom edge where they
cannot be seen or clicked. The menu does not scroll.

**Fix:** when the menu's computed height exceeds the screen height minus
a margin (say 32 px for the Deskbar shelf), limit the visible height
and add scroll arrows at the top and bottom of the column. The arrows
scroll the list by one item on click and auto-repeat while held.

The relevant code is in `src/kanso/apps/Deskbar/`. The menu is a
standard `BMenu` opened as a submenu of the Start button.

**Approach:**
- Subclass or patch `BMenu::Show()` / `BMenu::ScreenLocation()` so
  that an overlong submenu is clamped to the screen and gains scroll
  buttons. Haiku's `BMenu` already has private scrolling support
  (`fExtraMenuData->fScrollEnabled`); check if enabling it is enough
  before writing new code.
- If BMenu's built-in scrolling works, enable it for the Applications
  submenu and test. If it does not (Kanso's BMenu may have dropped
  the scroll code during the port), implement a minimal version:
  two `BView` arrow regions at the top and bottom, a clip rect on
  the item area, and a timer that shifts the item origin.
- Test on 800×600, 1024×768, and 1280×800 to make sure the arrows
  appear only when needed and that all entries are reachable.

**Do not:**
- Break submenus (Demos, Desktop applets, Preferences already use them).
- Change the Start button or the Deskbar shelf layout.
- Add horizontal multi-column layout (keep it single-column).

## Commit style

Commit as usual (`Ailang-author`, no trailer). One commit per item.
Push to main when done.
