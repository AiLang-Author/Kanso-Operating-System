# Grok brief: store apps that fail from the Start menu in R4

For Grok or another session. Each section below is one task and can go to a
different worker. The owner signs and publishes; you build, test and report.

## Rules for every task

- Do not touch Widevine/DRM, sign packages, or open `~/kanso-keys`.
- Do not edit `src/haiku-upstream` or `src/linux-upstream`.
- Commit as `Ailang-author <bob@pop-os.lan>`, no Claude or Grok trailer,
  named files only. Never force-push. Push only with the owner's OK.
- One toolchain: buildroot GCC 13.2. GCC 12 is banned.
- Raise the package version's last component on every repack
  (`5.2.2` becomes `5.2.2.1`), or installed systems keep the old one.
- Unsigned `.kpac` files go in `~/kanso-kpac-out/r4/`. No new folders.
- Prefer Qt over GTK. No GTK in a fix.

## How to test: the Start menu path, not a shell

A launch from a shell goes around what a user does. Test with
`scripts/kanso-app-sweep.sh` in Kanso OS main against a guest running the
R4 image (`Kanso-V1-Beta-R4-usb.img.xz`), signed in as admin:

```
scripts/kanso-app-sweep.sh --port 2225 --monitor /tmp/<your>.sock \
    --out <scratch>/sweep LibreOffice KMyMoney
```

It reads the menu from the `applications` table, asks Tracker to open the
entry exactly as a menu click does, watches for a window, asks the app to
quit and writes `results.txt` with one of OK, NOQUIT, NOWIN, EXIT, CRASH,
NOSTART per entry, plus a screenshot. A fix is done when its entry is OK.

Use your own guest disk and your own SSH port. The sweep kills the new
programs of the signed-in user, so never run it in a guest someone is
using.

## Task 1: LibreOffice does not start (NOSTART)

Store package: `libreoffice 24.8.7.2`. Sweep result: no process started.

What is known:

- No shared Qt 6 runtime is in the store. The catalog has no `qt6-*` and
  no `bglstub` package (checked 2026-12-26). `GROK_QT_RUNTIME.md` planned
  them; they were never published.
- `R4_RELEASE_PREP.md` lane C recorded a segfault in libkanso before the
  window when LibreOffice ran on the shared runtime.
- The recipe planned `24.8.7.2.1`; the store still carries `24.8.7.2`.

Do:

1. Find why Tracker starts no process. Check the menu row's `path`, that
   the file there exists and is executable, its launcher, and Tracker's
   output. A missing launcher target or library gives NOSTART, not CRASH.
2. Choose with the owner, before building: wait for the shared Qt runtime
   (task 5), or ship LibreOffice self-contained the way Telegram 7.1.3.1
   is (its own libraries, `$ORIGIN` RUNPATHs).
3. If it reaches the libkanso segfault, get a backtrace (gdbserver from
   `~/kanso-br/target/usr/bin` over an SSH tunnel; host gdb with
   `set sysroot target:`) and hand it to Claude with the steps. Do not
   patch libkanso to make it start.
4. Repack as `24.8.7.2.1`. Done when the sweep says OK and a document
   can be typed, saved, closed and opened again.

## Task 2: KMyMoney ends without a window (EXIT)

Store package: `kmymoney 5.2.2`. Sweep result: started and ended without
a window.

What is known (`Productivity-Office/kmymoney/kanso/HOLES.md` in the Kanso
App Store):

- It is stock 5.2.2 linked to one Qt stand-in, `libkf6qt.so`, in place of
  KDE Frameworks.
- The CSV and QIF plugins abort with `Q_CHECK_PTR` and are left out. Every
  other plugin loads and is then rejected as "not a KMyMoney plugin".
  Each plugin has its own copy of `pluginInterfaces()`, which is why
  `viewInterface()` is null inside it.
- The owner saw it run on the mule before the GCC 13 rebuild, so this is
  probably a regression of that rebuild or of the package layout.

Do:

1. Start it from a Terminal as admin and capture stderr and the exit code
   or signal. Find the abort.
2. Fix the cause, not the symptom. If `pluginInterfaces()` is the
   cause, give it one definition in one library that the plugins link,
   so every plugin sees the same object.
3. Repack as `5.2.2.1`. Done when the sweep says OK and a new file can be
   made, saved and opened again. Update `HOLES.md` with what you found.

## Task 3: apps that open a window but do not quit (NOQUIT)

Sweep result NOQUIT: the window opened, and the app was still running 10
seconds after `hey <app> quit`. Entries: Chart, BShisen, Minesweeper,
CoveredCalc, MrPeeps!, Ardour, Kasen, Samedi, SoundRecorder, PowerStatus,
ProcessController.

A user closing the window or picking Quit can leave a process behind, and
shutdown has to kill it. Usual causes: the app shows a "save changes?"
or first-launch alert (Samedi does: "First launch"), `QuitRequested()`
returns false, or a thread is not joined.

Do, per app:

1. Run the sweep for the one entry and look at its screenshot. An alert
   that asks a question is fine: record it and move on.
2. Otherwise find why `B_QUIT_REQUESTED` does not end it (gdb: where the
   threads are after the quit).
3. Fix in the app's own folder in the Kanso App Store. Built-in apps
   (PowerStatus, ProcessController) are in Kanso OS `src/kanso/apps`.
   Done when the sweep says OK.

## Task 4: Assistant and AutoRaise do not start (NOSTART)

Both are in "Desktop applets". Check each menu row's `path` and that the
program there starts from a Terminal. If AutoRaise is meant to be a
background add-on rather than a window, it should not be in the menu as
an app: say so, and the owner decides.

## Task 5: the shared Qt 6 runtime

Finish `GROK_QT_RUNTIME.md`: build and pack `qt6-base` (and the pieces it
lists), `qt6-imageformats` and `bglstub`, unsigned, for the owner to sign.
LibreOffice, FreeCAD and qBittorrent wait on it. Write
`docs/plan/QT_RUNTIME_REPORT.md` with the library table and each app's
sweep result.

## Task 6: upstream names

Iceweasel shows "Nightly" and Mail Hound shows "Thunderbird Daily" in
places. **The Iceweasel build is under the Widevine lock: do not change
anything in `src/kanso/apps/iceweasel` without the owner's written OK for
that exact change.** Find where each name comes from (branding folder,
`MOZ_APP_DISPLAYNAME`, `application.ini`), list it in the report, and stop
there.

## Report

One file, `docs/plan/R4_APP_FAILURES_REPORT.md`: per task, the cause, the
fix and commit, the new package version, and the sweep line before and
after.
