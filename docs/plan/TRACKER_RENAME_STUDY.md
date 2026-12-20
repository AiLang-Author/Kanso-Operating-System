# Study: renaming Tracker to File Manager

Status: study only. Nothing here is started. The owner decides the open
questions at the end, then this becomes Grok briefs, one per phase.

## Goal

The file manager is called Tracker, after the BeOS app. To people new to
the system the name says nothing. The goal is that nothing a user sees,
types or finds on disk says "Tracker":

- Users see **File Manager**: the window titles, Deskbar, the About box,
  the preferences panel, and help.
- The program and its files are named `FileManager`.

Desktop behavior does not change, and nothing breaks for apps that talk
to the file manager.

## Inventory (main at d58050f)

Haiku's sources, which are read-only, are not counted.

| What | Where | Count |
|---|---|---|
| "Tracker" anywhere | `src/kanso`, `scripts`, `config`, `cmake` | 304 files, 1466 lines |
| App signature `application/x-vnd.Be-TRAK` | Tracker, Deskbar, ProcessController, TextSearch, `OpenWithTracker.h`, the Iceweasel "reveal" patch, ... | 28 files |
| `kTrackerSignature` | code that finds the file manager | 26 files |
| `TTracker`, `TrackerSettings` (classes) | the Tracker kit | 24 files each |
| `tracker_*` (identifiers and files) | the Tracker kit | 53 files |
| `"Tracker"` as a string | settings, the translation context, window code, ProcessController, the rdef | 14 files |
| Tracker kit | `src/kanso/kits/tracker/` | 167 files |
| The app | `src/kanso/apps/Tracker/` (`main.cpp`, `Tracker.rdef`) | 3 files |
| Preferences panel | `src/kanso/preferences/tracker/` | |
| Service row | `init/Schema.ailang`: name `Tracker`, display `Tracker`, binary `/usr/bin/Tracker`, priority 48. Two `UPDATE ... WHERE name IN (...'Tracker'...)` lines | 3 statements |
| Settings folder | `FSFindTrackerSettingsDir()`: `~/config/settings/Tracker` | 1 |
| Scripting suite | `suite/x-vnd.Be-TRAK` (`hey Tracker ...`) | |

## Four layers of renaming

The name lives in four layers. Each costs and risks something different.

### Layer 1: what the user sees

- The app's name: `app_name_catalog_entry` and the name in `Tracker.rdef`.
- The translation context strings: `B_TRANSLATION_CONTEXT "Tracker"`.
- Window titles, menu items, alerts and error text that say Tracker.
- The Deskbar menu entry and the preferences panel ("File Manager
  settings").
- ProcessController's list of processes.
- The About box credits, help, docs and release notes.

This is low risk. It is about 30 files of string changes, and no
behavior changes.

### Layer 2: names on disk and at runtime

- **The program.** `/usr/bin/Tracker` becomes `/usr/bin/FileManager`, and
  the module becomes `lib/kanso/apps/FileManager.so`. Keep a
  `/usr/bin/Tracker` link for one release, for scripts and for people's
  habits.
- **The service row.** It becomes name `FileManager`, display
  `File Manager`, and binary `/usr/bin/FileManager`.
  - Systems that are already installed have a `Tracker` row, and
    `ON CONFLICT DO NOTHING` keeps it. So Schema needs a one-time
    migration: `UPDATE services SET name = 'FileManager', ... WHERE name = 'Tracker'`.
  - It must run before the two `WHERE name IN (...)` lines, which then
    name `FileManager`.
  - Any `depends_on` that says `Tracker` changes too. None do today;
    check again before starting.
- **The settings folder.**
  - `FSFindTrackerSettingsDir()` returns `~/config/settings/FileManager`.
  - On first run, if the new folder is missing and the old one exists, the
    old one is renamed. That is one `rename()` call, and nothing is copied.
  - Window positions, the desktop layout and the settings carry over.
- **The settings file.** `TrackerSettings` inside that folder becomes
  `FileManagerSettings`, in the same migration.
- **Packaging, the smoke tests and the stage script.** Every list that
  names the program by its path or its service name changes too:
  - `scripts/kanso-stage.sh`
  - `scripts/kanso-app-smoke.sh`
  - KPac or Depot entries
  - `kanso-first-login` scripts that wait for Tracker

This is medium risk. Upgrades are the hard part. Test it both on a fresh
image and on a system upgraded from an old one, where the old row and the
old settings folder exist.

### Layer 3: names in the code

- Folders: `kits/tracker` becomes `kits/filemanager`, and `apps/Tracker`
  becomes `apps/FileManager`.
- Classes: `TTracker` becomes `TFileManager`, and `TrackerSettings`
  becomes `FileManagerSettings`.
- Others: the `tracker_*` files, `kTrackerSignature`, and the CMake
  targets.

Users never see any of this. It is a very large mechanical diff (about
250 files). It conflicts with any work in flight, and it makes it harder
to compare against Haiku's sources when porting fixes across.

**Recommendation:** leave it, or do it last. If it is done, do it in
one scripted commit on a quiet day, when no lane has Tracker work open,
and keep the script in the commit.

### Layer 4: the app signature

`application/x-vnd.Be-TRAK` is how other programs find the file manager:
- Deskbar, "Show in folder", TextSearch, ProcessController and the
  Iceweasel "reveal" patch use it.
- Ported Haiku apps use it too: they send `B_REFS_RECEIVED` or scripting
  messages to it, or launch it by signature.

Two options:

- **A (recommended): keep the signature.** Users never see it. Nothing
  breaks, and every Haiku app keeps working.
  - CLAUDE.md already keeps app signatures as they are.
  - This is the single place "Tracker's" history stays, and only as an
    internal ID. List it in the study's final checklist as an intended
    exception.
- **B: a new signature, `application/x-vnd.Kanso-FileManager`.** The
  registrar would then have to answer lookups for the old signature with
  the new app.
  - That is a compatibility shim. It needs an entry in
    `SHIM_REGISTER.md` with an exit plan. That exit can never really
    happen, because ported apps will keep using the old ID.
  - Its only gain is a cleaner internal ID.

The scripting suite `suite/x-vnd.Be-TRAK` follows the same choice. With
option A, `hey Tracker` stops working once the app's name is File
Manager. Scripts should then use `hey FileManager`, or the signature.

## Order of work

1. **Layer 1 (user-visible strings).** Small and safe, with a visible
   result. It can ship in the next test build.
2. **Layer 2 (program, service row, settings migration).** Needs the
   upgrade test.
3. **Layer 4 decision.** Option A means there is no work.
4. **Layer 3 (code names).** Optional, and last.

Each step is its own brief and its own commit.

## Checks when done

- Grepping `src/kanso`, `scripts` and `config` for `Tracker` finds only:
  - the signature `x-vnd.Be-TRAK` (option A)
  - the suite name
  - the `/usr/bin/Tracker` compatibility link
  - the migration code that names the old row and folder
  - comments about Haiku's history
  - the code names in layer 3, if it is not done

  Every other hit is a miss.
- On a fresh image: Deskbar, window titles, the preferences panel,
  ProcessController and the About box all say File Manager. The service
  log says `start FileManager`.
- On a system upgraded from a Tracker build:
  - The desktop icons are where they were, and the window settings are
    kept.
  - There is one service row, `FileManager`.
  - `~/config/settings/Tracker` is gone, and `FileManager` holds its
    contents.
- Iceweasel "Show in folder", Mail Hound attachments, TextSearch "open
  folder", and Deskbar's file and folder menus all still open File Manager.
- `scripts/kanso-app-smoke.sh` passes for File Manager and Deskbar.

## Open questions for the owner

1. **The name shown to users:** "File Manager" (with a space) or
   "FileManager"? The program and folder names have no space either way.
2. **The signature:** option A (keep `Be-TRAK`, recommended) or B?
3. **Layer 3 (code names):** skip it, or do it later in one scripted
   commit?
4. **The `/usr/bin/Tracker` link:** keep it for one release, or drop it
   at once?
