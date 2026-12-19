# KansoOS UI Engineering & GUI Standards

Classic desktop pioneers—from early Apple Human Interface research to BeOS and Haiku—proved that software should adapt to human recognition rather than forcing people to memorize system internals.

## 1. Core Design Philosophy

1. **Discoverability Is First-Class:** A user should be able to look at any window and immediately see what is clickable, where settings live, and what an action will do—without reading manuals or guessing hidden UI zones.
2. **A Consumer OS Must Work Without a Terminal:** Falling back to text commands and hidden config files shifts engineering debt onto the user. If a system cannot be set up and maintained without opening a terminal, it has failed to be a consumer-grade OS. Even if the Terminal app were removed, every core setting and workflow must still work cleanly through graphical tools.
3. **Shortcuts Are Accelerators, Not Navigation:** Keyboard shortcuts serve a small class of power users for speed *after* they already know a workflow. Every feature must have a clear, visible graphical/pointer path first.
4. **Desktop Ergonomics First, Clean Touch Isolation:** Never cripple desktop PCs by forcing tablet/phone ergonomics onto mouse-and-keyboard workflows. Keep UI layout and input handling cleanly isolated so dedicated touchscreen controls can be added later without distorting the desktop.
5. **User Ownership & Zero Surprises:** Apps never hijack focus, spawn hidden background updaters, force cloud logins, or rearrange your workspace behind your back.
6. **Direct Manipulation & Honest Feedback:** Drag-and-drop works naturally, long tasks show real progress with a working Cancel path, and destructive actions state exact consequences before touching user files.
7. **BeOS & Haiku Heritage:** BeOS and Haiku were designed around these principles from day one—responsive per-window threads, single-purpose preference panels, natural drag-and-drop, and unmistakable controls.

## 2. App Store UI Integration Tiers (Honest Ratings Over Gatekeeping)

KansoOS welcomes ported applications, but uses a transparent UI Integration Tier on every `.kpac` listing instead of pretending quick ports match native software:

- **Tier 1 — Kanso Native (Gold / Verified):** Built directly on `app_server` (`BWindow`, `BView`, `BLayoutBuilder`), uses `ui_color`, integrates with `BFilePanel` / App Jail, and requires zero terminal setup.
- **Tier 2 — Well-Integrated Port (Silver):** Cross-platform toolkit (Qt, SDL, etc.) adapted cleanly with native window tabs, system theme colors, `BFilePanel`, MIME registration, and GUI settings.
- **Tier 3 — Low Integration (Flagged):** Unadapted ports with custom CSD borders, hardcoded themes, non-native file pickers, or terminal-only setup. Downloadable, but visibly labeled `"Foreign UI / Low Integration"`.

### 3. Ported Apps & Audit Rules (What Drops a Rating)

1. **No Foreign Window Chrome:** Drawing custom GTK/Electron titlebars instead of letting `app_server` manage window tabs drops an app to Low Integration.
2. **Replace Toolkit File Pickers:** Foreign file dialogs that ignore App Jail capability handles instead of using `BFilePanel` are flagged.
3. **Wrap CLI-Only Flags in a Native Launcher:** Ship a lightweight `BWindow` wrapper (`BCheckBox`, `BMenuField`, `BTextControl`) around CLI-only or dotfile-configured tools.
4. **Honor System Fonts & Colors:** Hardcoded pixel sizes and foreign themes ignoring `ui_color` reduce the UI rating.
5. **No "Mystery Meat" Controls:** Icon-only toolbars need `SetToolTip`; buttons must have visible borders/bevels.
6. **16ms Freeze & Bloat Ceilings:** Never block the `BWindow` looper >16ms; do not bundle Chromium/Electron when native system kits exist.

## 4. UI Engineering Standard & API Mandates

1. **Native Toolkit First:** Build desktop apps on `app_server` and the native BeOS/Haiku C++ kits (`BWindow`, `BView`). Respect the ~65 MB `app_server` and ~280 MB full desktop footprint.
2. **Use `BLayoutBuilder` Exclusively:** Hardcoded pixel coordinates (`BRect(10, 20, 150, 45)`) are banned. Use `BGroupLayout`, `BGridLayout`, and `BCardLayout`.
3. **Respect System Colors (`ui_color`):** Ban hardcoded hex backgrounds/text (`#FFFFFF`, `#1E1E1E`). Use `B_PANEL_BACKGROUND_COLOR`, `B_DOCUMENT_TEXT_COLOR`, and `B_CONTROL_HIGHLIGHT_COLOR`.
4. **Drag-and-Drop, MIME & `BFilePanel`:** Register MIME types, support `B_SIMPLE_DATA` drag-and-drop, and use `BFilePanel` (which integrates with App Jail capability handles).
5. **Expose `BMessage` Scripting (`GetSupportedSuites`):** Expose core actions via `BMessage` properties for automation and accessibility.
6. **Explicit Sandbox Boundaries:** Third-party GUIs run inside **App Jail** and must work cleanly when denied ambient access to the user's home directory.

## 5. Pre-Flight Checklist (Before Signing `.kpac`)

- **Visible Affordances & Zero Dark Patterns:** Clear borders/bevels/tooltips, full `BMenuBar` (no hamburger menus), `BStatusBar` + Cancel button for progress, no startup splashes/modals, no forced logins or telemetry.
- **Window Behavior:** `Cmd+W` / `Alt+W` closes window, `Cmd+Q` / `Alt+Q` quits app, last `BRect` frame restored on reopen.
- **Keyboard & Focus:** Every control reachable via `Tab`, activated via `Space`/`Enter`, dismissed via `Esc`.
- **State & Destructive Guards:** Destructive actions guarded by a specific `BAlert` naming the exact file/consequence.
- **App Jail Cleanliness:** Launches and operates cleanly without ambient home directory access.
