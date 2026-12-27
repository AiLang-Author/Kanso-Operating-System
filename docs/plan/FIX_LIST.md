# Kanso OS fix list

Known problems and jobs put off for later, in one place. Release notes take
their known problems from here.

- **Adding:** one row in the section for the release that should fix it. Say
  what a person sees, then what is known about the cause. Write "not checked"
  for a guess.
- **Fixing:** move the row to "Done" with the commit. Do not delete it.
- **IDs** are never used again. The next free one is F-049.

## R5

| ID | Part | Problem | What is known |
| --- | --- | --- | --- |
| F-001 | File system | Writing to the home folder is slow. A 5-minute stereo track took about 25 s to import into MediaWerks. | Each write that makes a file longer also updates its row in PostgreSQL and waits for the disk. `GROK_FILETREE_PERF.md` step 14 (`synchronous_commit = off` on the file-tree connections) is approved; no source sets it as of 7f989d2f. |
| F-002 | File system | The folder layout is a mix of Haiku and Linux habits and is hard to find your way in. | Owner wants this scoped before printing starts. Studies: `FILESYSTEM_LAYOUT.md`, `FILES_LAYOUT_STUDY.md`. |
| F-003 | Printing | No printer support. | After F-002. The test PC has a Brother USB printer, and the kernel makes `/dev/usb/lp0` for it. |
| F-006 | MediaWerks | A plug-in put in `MediaWerks/VST` may not load. | Home folders are mounted `noexec` on purpose. Needs a decision: a gated place for a person's own plug-ins, or store packages only. |
| F-007 | Iceweasel | The browser package does not pass the signing check. | Built on GCC 12.3 start files, bundled libraries the check cannot reach, no recorded App Store folder. Needs a GCC 13 build. The Widevine pieces stay locked (`check_widevine_lock.sh`), and DRM must be tested again. |
| F-008 | App Store | Add-on packages are left out of the store. | Flagged as needing repair in the App Store repo, `docs/plan/PORTS_PRUNE.md`. |
| F-009 | App Store | The website keeps listing a package after its file is gone. | `deploy/depot_scan.py` adds and updates rows and never removes one. |
| F-010 | SDK | No clang, Rust or Node in the Kanso SDK. | SDK 2.0.0 has GCC 13, CMake and Ninja. |
| F-011 | Apps | KMyMoney stops with an abort. | Not checked further. |
| F-012 | Apps | FreeCAD is built but not packed. | Its Python `yaml` module, packing and a test of the window are open. `libTKernel` still names GCC 12. |
| F-013 | Apps | LibreOffice is not split into shared packages. | Open since the R4 repack. |
| F-017 | MediaWerks | Useful menu items are missing: locations, big clock, plug-in manager, keyboard shortcuts, virtual keyboard, templates, archive, metadata, clean-up of unused files. | They were in the menu and did nothing, so they were taken out. Work lanes A, B, E to H in the App Store repo, `mediawerks/docs/plan/menu-lanes.md`. |
| F-030 | Media | No program can record from a microphone or line input. MediaWerks records silence there. | The media server links programs that play to the speakers, never programs that record: `link_default()` in `src/kanso/servers/media/AudioGraph.cpp` only handles playback. A capture stream that is opened anyway waits forever; MediaWerks froze at start in a test. Needed: the microphone service with its permission, designed in `GROK_CUBEB_MIXER.md` step 4 (`media_capture` socket, one grant per app, a sign in the Deskbar). MediaWerks opens the sound card itself from 9.11.0.3 on, so it can record without this service; other programs cannot. |
| F-034 | Media | Sound can click with a small buffer when a program uses a sound card directly. | Kanso gives no program realtime priority (the RTPRIO limit is 0). In a test VM MediaWerks was clean at a buffer of 1024 and lost a few samples a dozen times in 20 s at 256. Needed: a small realtime limit for the person who is logged in, or a service that hands it out. |
| F-036 | Media | A sound card that appears after login, such as a USB interface, may not be usable by a program that opens it directly. | Its `/dev/snd` files belonged to root in a test VM (R4.1, card removed and added again); those present at login belong to the person. `Dev_GiveSession` in `src/kanso/init/DeviceBroker.ailang` hands them over, and `Init.ailang` calls it only at login and logout. Needed: call it again when a device is added. Until then: log out and in. Not tried with a real USB card. |
| F-037 | MediaWerks | A song or MIDI file whose tempo changes is played at its first tempo throughout. | MediaWerks counts beats with one tempo per song. The engine can do tempo maps; the arrange window, the ruler and the grid cannot yet. |
| F-014 | Kanso PC | The link `/usr/lib/gcc/x86_64-buildroot-linux-gnu/12.3.0` to 13.2.0 is still there. | Only for the Chromium build that is running. Remove it when that ends. |

## Check before R4 ships

| ID | Part | Problem | What is known |
| --- | --- | --- | --- |
| F-015 | Image | The 2 GB system image had about 80 MB free. | On an image not grown to its disk, the Widevine download filled it and PostgreSQL crashed. Live USB was not tested. |

## Done

| ID | Part | Problem | Fixed in |
| --- | --- | --- | --- |
| F-016 | Iceweasel | Prime Video and other DRM video did not play on a new install. | b76bd058 |
| F-004 | MediaWerks | An exported mix did not sound like the session, and stopped after 3 minutes. | The mixdown is now rendered by the engine, through faders, mutes and effects. Raw stems stay raw and say so. Kanso App Store repo, MediaWerks 9.11.0.2. |
| F-018 | MediaWerks | Only one clip and one track can be selected at a time. | Several clips and tracks, by box, shift-click and the Select menu. App Store repo, 631e275. |
| F-019 | MediaWerks | Reverse, Pitch Shift, Bounce and similar freeze the window while they work on a long clip. | They run in the background, with progress and Cancel. App Store repo, 631e275. |
| F-020 | MediaWerks | No way to switch between playlists (takes) of a track. | Track > Playlist: switch, new, copy, rename. App Store repo, 631e275. |
| F-021 | MediaWerks | Some edits could not be undone: MIDI notes, Insert and Remove Time, sections, clip names, Lock, Opaque and Layering. | One undo step each. Duplicating a track keeps the steps before it; undoing it is F-022. App Store repo, 11d608a. |
| F-022 | MediaWerks | Adding, removing and renaming a track, and renaming a playlist, could not be undone. | One undo step each; a removed track comes back with its clips, plug-ins, sends and place. Track > Rename Track is new. App Store repo, 1f15d4d. |
| F-023 | MediaWerks | Crash while removing a track. | An old race in the engine: the audio thread told a track about its cables while the track was being deleted. MediaWerks now keeps it a few cycles longer; the engine itself is unchanged. App Store repo, 1f15d4d. |
| F-024 | MediaWerks | With more than about 8 tracks, the other strips and Master could not be reached in the console. Only the first 8 meters moved. | The strips scroll, Master stays at the right, all meters move. App Store repo, 8b33dcb. |
| F-025 | MediaWerks | Save, Save As, Rename, Snapshot, New and Open failed without a word. | A message says what did not happen and why. App Store repo, 5e346e8. |
| F-026 | MediaWerks | Save As with an empty session dropped unsaved changes. | It asks to save first. App Store repo, 5e346e8. |
| F-027 | MediaWerks | A snapshot replaced one of the same name without asking. | It asks. App Store repo, 5e346e8. |
| F-028 | MediaWerks | Stopping a recording threw away every undo step, and the take could not be undone. | A take is one undo step. App Store repo, 7cd9027. |
| F-029 | MediaWerks | Delete did nothing on an automation point, and Backspace could remove an old point in place of the clip. | Both act on what was clicked last. App Store repo, 7cd9027. |
| F-031 | MediaWerks | A MIDI keyboard could not be played or recorded. | MIDI input is on, and an armed MIDI track hears every keyboard. App Store repo, 29e8f58. |
| F-032 | MediaWerks | With two MIDI clips on a track, notes and Transpose, Quantize and similar changed the first clip only. Legatize cut chords short. | They change the clip that is meant, and chords stay whole. App Store repo, 29e8f58. |
| F-033 | MediaWerks | The piano roll showed old notes after an undo, had no undo keys, and moving several notes took several undo steps. | It follows every change, Alt-Z works in it, one edit is one step. App Store repo, 29e8f58. |
| F-005 | MediaWerks | The NAMp-rations plug-in did not load. | It loads and has a native window, with no X11 in it. Built with GCC 13. App Store repo, NAMP; needs MediaWerks 9.11.0.4. |
| F-035 | MediaWerks | Import offered MIDI files and then refused them. | They import by menu and by dragging, one track for each part. App Store repo, 5159c1d. |
| F-039 | MediaWerks | Every VST3 plug-in was gone after a song was saved and opened again. | It is put back in its place with its settings, which were in the file all along. App Store repo, 5159c1d. |
| F-040 | MediaWerks | A plug-in lost its settings when it was removed and brought back by undo, or when another was added to the track. | It keeps all of them. App Store repo, 5159c1d. |
| F-041 | MediaWerks | Undoing an edit also took away a plug-in added after it. With the plug-in scan off, any undo took away all plug-ins. | Adding and bypassing are undo steps, and a plug-in that is not in the list stays. App Store repo, 5159c1d. |
| F-042 | MediaWerks | The time signature was back at 4/4 after a song was opened. | It is read from the song. App Store repo, 5159c1d. |
| F-043 | System | Programs failed on text in old character sets, such as Latin-1, KOI8-R and Shift-JIS. | The image had no conversion tables. They are in from the next image. 3b9509e4 |
| F-038 | MediaWerks | The small sliders in the FX panel did not follow knobs turned in the window of a plug-in. | They do, also in the detached console. App Store repo, 34d2a5b, in 9.11.0.5. |
| F-044 | MediaWerks | Plug-ins without a window of their own showed only 8 settings, such as 8 of the 24 of ACE EQ. | A native window with all of them. App Store repo, 983adcc, in 9.11.0.5. |
| F-045 | MediaWerks | Long names of settings ran under their sliders in the FX panel, such as "Frequency 1" of ACE EQ. | They are cut to the room they have. App Store repo, 802d3fc, in 9.11.0.6. |
| F-046 | MediaWerks | Opening the X11 window of a plug-in made with JUCE, such as Surge XT, crashed the program. | X11 plug-in windows are off; these plug-ins get the window with all settings. App Store repo, 802d3fc, in 9.11.0.6. |
| F-047 | MediaWerks | A plug-in window taller than the screen was cut off at the bottom. | Native windows that can change their size are made to fit and can be resized. App Store repo, 539fa49, in 9.11.0.6. |
| F-048 | Plug-ins | In NAMp, Rations Pedals and Big Bubble Muff the mouse wheel turned knobs the wrong way round. | Up is more now. App Store repo, 0b0b691, in namp 1.0.1.1, rations-pedals 0.2.0.1 and big-bubble-muff 0.1.0.1. |
