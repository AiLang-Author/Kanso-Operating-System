# Fewer panels, fewer apps: proposal

Status: the owner agreed on 2026-12-30 to move the demos to the App Store.
The rest is for the owner to decide. The owner doubts that one window can
hold this much and wants to see a mockup first. Nothing is built. Made from the menu list
(`src/kanso/data/deskbar/categories`) and the source tree, not from using
each program. 2026-12-30.

The Preferences menu lists 24 programs. The owner's Settings plan has eight
headings. This maps one to the other: one Settings window, eight pages.

| Page | Takes in |
|---|---|
| Personalization | Appearance, Backgrounds, Deskbar, File Manager, Notifications, NightAndDay |
| Display | Screen |
| Devices & Input | Input, Keymap, Shortcuts, KeyCursor, Joystick Setup, Bluetooth, Printers |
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

## Apps

| Proposal | Programs |
|---|---|
| Replaced by KansoTask (owner's plan) | ActivityMonitor, Pulse, DiskUsage, ProcessController's pop-up |
| Check against KansoTask, probably the same job | TaskManager, ServicesWatcher |
| One "About this PC" | AboutSystem, SystemInfo, Devices |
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
