# Brief: start session services without the half-second queue

## The problem

Deskbar appears about 4 s after login. Only about 1.3 s of that is
Deskbar. The rest is `ServiceDaemon.ailang`: `Svc_Launch` calls
`Svc_WaitAlive` after every launch. That function polls 10 × 50 ms, and
the start loop waits for it before it launches the next service.

These are the start times in one boot, in seconds since boot, read from
`/proc/<pid>/stat` field 22:

```
221.31  kanso-svc (session)
221.32  registrar
221.82  app_server      +0.5
222.32  input_server    +0.5
222.83  print_server    +0.5
223.33  Tracker         +0.5
~223.8  Deskbar         +0.5
```

The system kanso-svc runs the same 0.5 s queue: net_server, media_server,
mount_server, bluetooth_server. Deskbar's only dependency is app_server,
which was ready about 2 s before Deskbar started. A Deskbar restart costs
120–180 ms of CPU.

## The fix

1. `Svc_LaunchAll`: in one pass, launch every service whose `depends_on`
   is ready. Do not wait after each launch. Keep the 100 ms retry for
   services whose dependencies are not ready yet.
2. Drop the blocking `Svc_WaitAlive` call from `Svc_Launch`, at first
   start and on restart. The launch record already holds `started`
   (offset 64, monotonic ms). When a service exits, an exit less than
   500 ms after `started` counts as an early death. Give it the treatment
   `Svc_WaitAlive`'s failure gets now: the backoff (0.5 s doubling to
   30 s), the wait for `depends_on`, the ten-restart give-up, and the
   `EXIT_RUNAS` / `EXIT_EXEC` codes logged the same way.
3. Keep this case working: input_server killed together with app_server
   is relaunched only once app_server is up again, and it keeps being
   retried until it stays up (see the comment above `SvcState`).
4. Priority order stays the launch order within a pass. Nothing else
   changes: no new service, no change to `run_as`, `env_vars` or
   dependencies.

## Check

- Read the start times in QEMU after a login, as above. Deskbar and
  Tracker should start within about 0.2 s of app_server's socket being
  ready, not 2 s later. Put the before and after times in the commit.
- Kill app_server and input_server together. Both come back, and the
  keyboard and mouse work.
- Point one service at a missing binary in a test row. It backs off,
  gives up after ten tries and logs it. Then remove the row.
- Boot line `[INIT] access OK` unchanged. Session switch and log out
  still stop and start the session services.

## Rules

- This is `/usr/sbin/kanso-svc`, not init. Build it with
  `cd src/kanso/init && ./ailangc.sh <ailang.x> ServiceDaemonMain.ailang -o kanso-svc`
  (as `kanso-dev.sh` and `kanso.mk` do), with AILang cf417014 or later.
- Test in QEMU, signed in, and reboot once with the new kanso-svc before
  it goes near the PC. Keep the old binary beside it.
- One commit, pushed to main when it passes.
- Do not build or run the GPU programs in AILang `dev/compiler-regression`.
