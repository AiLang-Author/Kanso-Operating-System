# Brief for Grok: Ctrl+Alt+Del team monitor and desktop recovery

From the owner: "IF deskbar crashes, publish a terminal with a reboot shut
down or restart desktop option". Ctrl+Alt+Del does nothing on Kanso today;
the owner tested it.

## Why it is missing

In Haiku, input_server's keyboard add-on opens the team monitor on
Ctrl+Alt+Del:

- `src/haiku-upstream/src/add-ons/input_server/devices/keyboard/TeamMonitorWindow.cpp`
  (761 lines)
- `TeamMonitorWindow.h`, `TeamListItem.cpp/.h`, `TeamMonitor.h` in the same
  folder

Kanso replaced that add-on with `src/kanso/servers/input_server/
EvdevInputDevice.cpp` and did not port the team monitor.

## What happened on the mule (2026-12-24)

At 15:00:10 UTC the session Deskbar exited (-1). A Deskbar started by hand
as root (its output is `/tmp/deskbar.log`) held the signature. kanso-svc's
ten restarts each printed `BApplication::InitData() failed: Already
running`, and kanso-svc gave up. At 16:51:47 the root copy segfaulted in
`TBarApp::_CacheTeamIcon` (a null `Bits()`). Nothing restarted Deskbar,
and there was no way back short of SSH.

Already fixed in bcf7564f (not built yet):

- `_CacheTeamIcon` drops a bitmap that has no bits.
- Past ten restarts, kanso-svc retries every five minutes instead of giving
  up.

## Build

1. **Port the team monitor into Kanso's input_server.** Put it under
   `src/kanso/servers/input_server/` (`TeamMonitorWindow.cpp/.h`,
   `TeamListItem.cpp/.h`). Port to Linux; don't shim. The team list comes
   from `be_roster` (`GetAppList`, `GetRunningAppInfo`). Kill uses
   `kill_team` (pidfd + `pidfd_send_signal` in libkanso). Keep the Haiku
   layout and strings. Copyright lines stay.
2. **Ctrl+Alt+Del opens it.** Watch for the key in
   `EvdevInputDevice::Handle` (or an input filter in input_server) for left
   or right Ctrl, plus Alt, plus Delete, before the event is enqueued.
   Swallow that key event. A second press while the window is open brings
   it to the front.
3. **Buttons:**
   - Kill application, Quit application, Open Terminal, Cancel: as in
     Haiku. Terminal is `application/x-vnd.Kanso-Terminal`.
   - Replace Force reboot with Restart and Shut down. They go through
     `BRoster::Private().ShutDown(reboot, false, false)`, so apps get to
     quit.
   - Restart the desktop: see step 4.
4. **Restart the desktop goes through kanso-svc, not `be_roster->Launch`.**
   A loose `Launch` makes an unmanaged copy, the same problem the mule hit.
   Add one verb to the session daemon's control socket
   (`src/kanso/init/Control.ailang`, `Svc_HandleCtl`):
   - Request `RESTART <name>\n`. Allowed only for a peer that
     `Ctrl_Allowed` accepts, and only for a service whose `run_as` is
     `@session`. Reply `OK\n` or `ERR <reason>\n`.
   - kanso-svc stops that service's process if it is running, clears its
     restart count, and starts it now.
   - The socket is `@kanso/init/svcctl/<uid>` (`Svc_CtlName`). Keep the
     protocol this narrow: no other verbs and no paths.
   - The team monitor sends `RESTART Tracker` and `RESTART Deskbar`.
5. **Crash notice.** input_server watches the roster (`StartWatching`,
   `B_REQUEST_LAUNCHED | B_REQUEST_QUIT`). If Deskbar or Tracker quits and
   is not running again 5 s later, open the team monitor on its own with a
   line at the top: "Deskbar quit unexpectedly." (or Tracker). The buttons
   are the same. This adds no new process and no new service.

## Rules

- AILang: flatten nested calls into named locals (call-order miscompile),
  keep immediates under 2^31, and at most 6 inputs per function. The
  existing `Ctrl_Allowed` has a nested `And(...)`; leave it alone.
- One function per operation. Files around 2000 lines. No library
  shell-outs. No new daemon, no policy framework.
- Never start Deskbar, Tracker or any session app as root. Test as the
  signed-in account.
- Build after the GCC 13 rebuild of `~/kanso-br` is done (the owner says
  when). Use `scripts/kanso-dev.sh --port 2224 build push` for the mule.
  Ask the owner before touching the mule: they test on it.
- Commit as Ailang-author and stage named files only. No force-push.

## Test on the mule

1. Ctrl+Alt+Del opens the window; the team list matches `roster`.
2. Kill a test app: it is gone from the list and from `roster`.
3. Restart the desktop with Deskbar running: Deskbar comes back under
   kanso-svc (its parent is the session kanso-svc), not as a loose copy.
4. `kill -SEGV` the session Deskbar as admin. Within about 5 s the team
   monitor opens with "Deskbar quit unexpectedly." Restart the desktop
   brings it back.
5. Open Terminal works with Deskbar gone.
6. Restart and Shut down quit apps and go through Init.
7. A `RESTART` from another account's uid gets `ERR permission`. A
   `RESTART kpac_activate` (not `@session`) gets an `ERR`.

Write `docs/plan/TEAM_MONITOR_REPORT.md`: commits, each test step with its
result, and screenshots of steps 1 and 4.
