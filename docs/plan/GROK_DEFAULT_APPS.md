# Brief for Grok: preferred and default applications

Make "which app opens this" work everywhere: links, files, Tracker,
FileTypes, and the Gecko apps. Work on `main` in `~/kanso-wt/main`; the
Mail Hound engine is in `~/Kanso-App-Store/Internet-Networking/mailhound`. Read `CLAUDE.md` first, then
`docs/plan/SANDBOX.md`, especially "Links out of a jail".

## Where things stand (commits 5b1b777, 3973e18; Kanso-Ports 3cb043152)

- Kanso keeps the Haiku model. A type in the MIME database
  (`application/x-vnd.Be.URL.https`, `text/html`, `message/rfc822`, ...)
  has `META:PREF_APP`, the signature of its preferred app. An app lists
  the types it can open in its resources (`SUPPORTED_TYPES`).
  `mimeset` copies those into the database.
- The system database is `/usr/share/kanso/mime_db`, built at boot by
  `scripts/kanso-bootattrs.sh` (guest: `/usr/lib/kanso/kanso-bootattrs`),
  which also runs `mimeset --mimedb ... /usr/bin`. A user's own database
  is under `$XDG_CONFIG_HOME/kanso` (`libkanso/image/paths.cpp`,
  `B_USER_SETTINGS_DIRECTORY`). The registrar's MIME manager writes it.
- Defaults are hardcoded: `ensure_browser` in kanso-bootattrs writes
  Iceweasel's signature for http, https, text/html, text/xml and
  application/xhtml+xml, where the preferred app is empty or a placeholder.
  Nothing else has a default.
- Links from a jailed app work: `BRoster::OpenURL` -> registrar
  (`servers/registrar/UrlOpener.cpp`) -> preferred app. http, https and
  mailto only. Tested by `RosterLaunch.OpenUrl*` and on the guest (Gmail
  OAuth from Mail Hound opens in Iceweasel).
- Mail Hound declares no types (`Internet-Networking/mailhound/Mailhound.rdef`
  has none), so mailto goes nowhere.
- Gecko's handler (`uriloader/exthandler/haiku/nsMIMEInfoHaiku.cpp`, in
  patches `0007-haiku-exthandler.patch` and `0003-haiku-exthandler.patch`)
  shows an empty list when it asks the user to choose another app.
- A jailed app sees only the system database, never the user's.

## What to build, in this order

1. **Defaults from data, not code.** A file in `src/kanso/data` mapping a
   type to a signature (browser, mail, text editor, image viewer, music,
   video, archive, PDF if there is a viewer). kanso-bootattrs applies it
   with the same rule `ensure_browser` uses: write only where the preferred
   app is empty or a placeholder, so a FileTypes choice survives a rebuild.
   Replace `ensure_browser` with it.
2. **Apps declare what they open.** Add `SUPPORTED_TYPES` to the rdefs of the
   shipped apps that open documents and have none. Mail Hound: `mailto`
   (`application/x-vnd.Be.URL.mailto`), `message/rfc822`, `text/x-email`.
   Its launcher (`Mailhound.cpp` `ArgvReceived`, `RefsReceived`) passes a
   mailto URL or a .eml file to the running engine, as the Iceweasel
   launcher does with `-new-tab`. Check what Thunderbird's command line
   wants (`-compose`, or the bare URL).
3. **FileTypes works.** Setting a preferred app for a type in FileTypes
   writes the user's database, survives a reboot and a re-login, and takes
   effect without restarting the registrar. Check the "Application types"
   window too. Test on the guest.
4. **Tracker's Open With** lists the apps that support the file's type, in
   order (preferred first, then by supertype). Opening with one works.
   "Always use" in Gecko's dialog stores Gecko's choice only; it does not
   write the Kanso database.
5. **Gecko's chooser.** In `nsMIMEInfoHaiku`, fill the list of possible
   handlers from `BMimeType::GetSupportingApps`. Keep one patch file per
   engine, the same text in both. Both engines must build and pass
   `tests/check_series.sh`.
6. **Files out of a jail: design first, no code.** Iceweasel's "open the
   downloaded file" calls `BRoster::Launch(&ref)` from inside its jail,
   which cannot work, and must not be made to work by widening the jail.
   Write a short design in `docs/plan/SANDBOX.md` under "Documents": the
   path is a jail path (`/root/Downloads/x`); the registrar or jaild would
   have to map it back, and accept only paths inside a share the app was
   granted. Stop there. Claude reviews it before anyone writes it.

## Rules

- `docs/plan/SANDBOX.md`'s rules hold. Never widen a jail to make an open
  work. A jail may read public system data only; the user's database stays
  out.
- The registrar's URL list stays narrow (http, https, mailto). Adding a
  scheme needs a reason in the commit message.
- Use the VFS for the user's database. Do not move it outside
  `/users/<name>`, and do not use DEV MODE paths.
- Rebuilding an engine: `build.sh` in the app's directory. A changed
  patch does not reapply to an unpacked tree. Edit the tree and the patch
  together, and diff them (`patch -p1` into an empty directory, `cmp` the
  file). If configure reruns and the build stops on
  `KeyError: 'ALLDEFINES'`, run the configure phase alone
  (`MAILHOUND_PHASE=configure` / `ICEWEASEL_PHASE=configure`), then build.
  The rebuild after a reconfigure takes about two hours.
- The engines link `~/kanso-br/target/usr/lib/libbe.so`. When you add libbe
  API, copy the new `build-guest/kanso-lib/libbe.so` there first.
- Tests next to the code. Guest checks through `scripts/kanso-dev.sh push`;
  no full image rebuild. The real PC is off limits.
- Commit as Ailang-author, named files only. Do not push.

## Done means

- A fresh guest boot: clicking an https link in Mail Hound opens Iceweasel
  (no regression); a mailto link in Iceweasel opens a Mail Hound compose
  window; double-clicking a .txt, a .png, an .mp3 in Tracker opens the
  default app.
- FileTypes changes the app for .txt; Tracker then uses it, after a reboot
  too.
- Gecko's "choose another app" lists real apps.
- The file-out-of-a-jail design is written and not implemented.
