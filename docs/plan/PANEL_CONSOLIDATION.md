# Fewer panels, fewer apps: proposal

Status: the owner agreed on 2026-12-30 to one Settings window with an
advanced option, to move the demos to the App Store, and to one About this
PC. The rest of the apps table is still for the owner to decide. Nothing is built. Made from the
menu list (`src/kanso/data/deskbar/categories`) and the source tree, not from
using each program.

The Preferences menu lists 24 programs. The owner's Settings plan has eight
headings. This maps one to the other: one Settings window, eight pages.

| Page | Takes in |
|---|---|
| Personalization | Appearance, Backgrounds, Deskbar, File Manager, Notifications, NightAndDay |
| Display | Screen |
| Devices & Input | Devices, Input, Keymap, Shortcuts, KeyCursor, Joystick Setup, Bluetooth, Printers |
| Sound & Video | Media, Sounds |
| Network | Network |
| Power | the power page now in KansoTask, PowerStatus settings |
| Users & Security | Users |
| Language & Time | Locale, Time |

- **FileTypes and DataTranslations** are for experts. Reach them from the
  File Manager's settings, not from a page of their own.
- **Preferences and SuperPrefs** are launchers for the other panels. The
  Settings window replaces them.
- The Deskbar and File Manager entries are 30-line programs that only open
  another program's window. They need real pages.

## The window

- Eight pages in a list on the left, tabs inside a page. A tab holds one
  subject and fits without scrolling.
- Search covers every setting on every page, by name. Choosing a result
  opens its tab.
- Large editors stay windows of their own, opened by a button: keyboard
  layout, shortcuts, file types, data translations. Folding those in would
  make the window too much.
- Changes apply at once. The Revert button says how many changes the open
  tab has ("Revert 2 changes…") and is greyed out when there are none. It
  lists each one with its value now and the value it goes back to. A person
  can revert one, all of them, or keep them.
- Controls for the administrator are visible to other accounts, greyed out
  and marked "Administrator only".

## Advanced settings

One checkbox at the bottom, "Show advanced settings". Same window, same
pages: it adds options where they belong. There is no separate advanced page.

- Off by default. Remembered per account.
- A tab with only advanced settings appears when it is on.
- An advanced setting that was changed from its default stays visible when
  it is off. Nobody should have to hunt for what they changed.
- Search always finds advanced settings, marks them, and turns the option on
  when one is chosen.
- It is not a permission. What only the administrator may change is checked
  by the service, with the option on or off.
- What a household needs stays out of it, even when it is rare: fixed IP and
  DNS, and the lock on other accounts' networks.

First list, to adjust when each page is built:

| Page | Advanced |
|---|---|
| Personalization | decorator, antialiasing, single colors, background per workspace, icon label outline, number of recent items, notification position, file types, data translations |
| Display | resolution per workspace |
| Devices & Input | mouse type, acceleration, focus mode, accept first click, tapping sensitivity, layout editor, shortcuts, joystick, all devices |
| Sound & Video | restart media services |
| Network | third DNS server, search domain |
| Power | deep idle |
| Users & Security | allow command-line tools |
| Language & Time | hardware clock in GMT or local time |

## Network page

- **Wi-Fi list.** Each network shows signal bars and a closed or open
  padlock, and the same in words ("Fair signal, WPA2"), so nothing depends on
  the icon or its color alone. `wireless_network` already carries
  `signal_strength` and `authentication_mode`.
- **Address and DNS.** Choose the adapter first: Ethernet (wired) or Wi-Fi.
  IP address is Automatic (DHCP), Manual or Disabled. DNS is Automatic or
  Manual, on its own, so the address can come from DHCP while DNS is fixed.
  Fields for manual values appear only when chosen. With DHCP the tab shows
  the address in use.

## About this PC

A window of its own, not a page in Settings. It replaces AboutSystem and
SystemInfo.

- The picture stays at the top, as it is now: `kanso_logo.png`, and
  `kanso_logo_dark.png` with dark colors. The owner wants it kept.
- **Overview:** version, kernel, processor, graphics, memory and time
  running, then live bars for processor, memory and boot disk. Those bars are
  what SystemInfo shows.
- **Credits and licenses:** today's text, complete. Licenses require it.
- "All devices…" opens the device list in Settings. "Open KansoTask" is for
  more detail on load.
- Keep the signature `application/x-vnd.Kanso-About`: `urlwrapper` and
  `InterfaceDefs.cpp` start About by it.
- SystemInfo is a store package by other authors (MIT). Write the bars new,
  or keep its notice if code is taken from it. Its menu entry goes when About
  is done.

**The device list is in Settings,** under Devices & Input > All devices, not
in About (owner, 2026-12-30). It is an advanced tab with a filter, the list,
and the details of the chosen device. It only shows devices: today's Devices
program cannot disable a driver, and this does not add it.

## Apps

| Proposal | Programs |
|---|---|
| Replaced by KansoTask (owner's plan) | ActivityMonitor, Pulse, DiskUsage, ProcessController's pop-up |
| Check against KansoTask, probably the same job | TaskManager, ServicesWatcher |
| One "About this PC" (owner agreed) | AboutSystem, SystemInfo |
| A tab in Settings (owner agreed) | Devices |
| Out of the image, into the App Store | Chart, FontDemo, GLTeapot, Gradients, Kanso3d, Mandelbrot, OverlayImage, Playground |
| Only with "Allow command-line tools" | the Development category |

## Order

1. Settings database first (GROK_SETTINGS_V6.md). The conversion is in
   libkanso, so a merged page can keep using the old panels' nodes and
   nobody loses a setting.
2. The Settings window, starting with Network and Language & Time. Network
   gets new controls in V6 anyway.
3. Move the remaining panels page by page. Delete each old panel when its
   page is done, in the image and in `kanso-br/build/kanso-custom`.
4. The apps table.

A page asks for the administrator only at the control that needs it. The
rest of the page works for every account.
