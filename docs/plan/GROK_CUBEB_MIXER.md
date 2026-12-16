# Brief: app audio through the Kanso mixer (cubeb backend)

For Grok. Claude reviews the socket and jail parts before merge.

## The goal

Every app's sound takes one path: **app → mixer → output.**

- The mixer is `media_presenter` (`src/kanso/kits/media/presenter/`). It holds
  `MixerNode` and the output clock. It sends the mix to PipeWire, and PipeWire
  only drives the sound hardware.
- Iceweasel and Mail Hound play through the mixer, from inside their jails.
- A jail gets a playback connection to the mixer. It gets no `/dev/snd`, no
  PipeWire socket and no ALSA config.
- The microphone is a separate permission (step 4). An app hears the mic only
  if it was granted the microphone, *and* the user allowed that page or call
  (Gecko's own getUserMedia prompt stays on), *and* the session shows that the
  mic is live. Iceweasel needs it for video chat.

## What is broken today (seen on the real PC, 2026-12-15)

1. **Native apps can't reach the mixer.** `ServiceFd.cpp` names the socket
   `\0kanso/<geteuid()>/service/<name>`. The mixer runs as root, so it listens
   on `kanso/0/service/media_rings`. Desktop apps run as the signed-in account
   (since fefe165, 12 Dec) and connect to `kanso/1000/service/media_rings`,
   where nothing listens.
2. **Iceweasel doesn't use the mixer at all.** Its mozconfig has
   `--enable-audio-backends=alsa`. In the jail there is no sound device and no
   ALSA config, so `iceweasel.log` shows `OpenCubeb() failed to init cubeb`
   for every video, and the video plays silently. Before the jail (13 Dec
   image), ALSA reached PipeWire directly. That path must not come back.
3. **The mixer trusts any connection.** `Engine.cpp` calls
   `accept(listenFd, NULL, NULL)` and checks only `hello.magic`. It doesn't
   look at the peer's credentials or check `rate`, `channels`, `stride` and
   `slots` against what it supports.

## The work, in order

### 1. One mixer socket for the whole system

- The mixer listens on one fixed name that doesn't depend on the caller's
  uid, for example `\0kanso/system/service/media_rings`. Do the same for
  `media_beep` and the clock service. Keep the `ServiceFd` API, and give it an
  explicit system-service variant rather than changing every caller's meaning
  silently.
- On accept, read `SO_PEERCRED`. Accept when the peer uid is root or the
  session uid (`/run/kanso/active-uid`). Refuse anyone else. A jailed app runs
  as the session uid, so it passes.
- Validate the hello before mapping anything: magic, `rate == 48000`,
  `channels == 2`, `stride == kRingStride`, and a slot count with an upper
  bound. Check the memfd's size with `fstat` before `mmap`. A bad hello closes
  the connection and logs one line.
- Playback only. This socket never carries capture; the microphone has its
  own socket (step 4).
- **Done means:** a desktop app running as admin plays a tone through
  `BSoundPlayer` and you hear it on the PC's HDMI. `MediaPlayer` playing an
  .mp3 counts.

### 2. A cubeb backend for the mixer

- Add a Kanso backend to the cubeb in the Firefox tree
  (`media/libcubeb/src/cubeb_kanso.cpp`), as a new patch in
  `src/kanso/apps/iceweasel/patches/`. Make the same patch in Kanso-Ports for
  Mail Hound (`thunderbird-160.0`).
- The backend connects to the mixer socket from step 1 and sends a
  `RingHello` with a memfd ring and an eventfd. It needs no `BApplication`
  and no media roster: Gecko's audio thread isn't a looper. If the existing
  `BufferProducer` client code (`BufferProducer.cpp:494`) can be called
  without the roster, reuse it. Otherwise speak the ring protocol directly
  from `ConnectionRing.h` and `ServiceFd.h`, linking libbe for those.
- Implement what Gecko needs:
  - `init`, `get_max_channel_count` (2), `get_preferred_sample_rate` (48000),
    `get_min_latency`;
  - `stream_init`, `start`, `stop`, `destroy`;
  - `get_position` from the frames the mixer has consumed;
  - `set_volume`.
- Gecko resamples and downmixes to what the backend reports, so the backend
  only ever sends 48 kHz stereo int16.
- Input streams come in step 4. Until then, return
  `CUBEB_ERROR_NOT_SUPPORTED` for capture.
- mozconfig: `--enable-audio-backends=kanso`, with ALSA removed, so a
  silent fallback to a device the jail lacks can't happen.
- **Done means:** a YouTube video in Iceweasel plays sound on the PC's HDMI,
  and pause, seek and the volume slider work. Mail Hound plays its new-mail
  sound.

### 3. The jail

- jaild needs no change if the mixer socket is abstract: the jail shares the
  network namespace, as the registrar socket already does
  (`docs/plan/SANDBOX.md`, "Links out of a jail"). Confirm it, and don't add
  binds.
- Write a short section in `docs/plan/SANDBOX.md`: what the jail can reach
  for audio (playback through the mixer, and the microphone only when
  granted), and what it can't (devices, PipeWire).

### 4. The microphone, as a permission

**Design first.** Write the design into `docs/plan/SANDBOX.md` and stop for
Claude's review before writing code. It must cover:

- **Where the mic comes from.** The mixer already opens a PipeWire capture
  stream (`kanso-capture` in `PipeWireBackend.cpp`) and drops the buffers.
  It keeps that stream and serves it out of its own process. Apps never touch
  PipeWire or ALSA.
- **Its own socket.** For example `\0kanso/system/service/media_capture`,
  separate from playback, so a playback connection can never turn into a
  capture one.
- **Who may connect.** The mixer reads `SO_PEERCRED` and resolves the peer
  pid to its app:
  - jaild knows which sandbox it started each pid in;
  - an unjailed native app is identified by its signature through the
    registrar.

  The mixer then checks a **microphone grant** for that app in PG, in the same
  place as the other sandbox grants (`Cap_Grants` and `sandboxes` in
  `src/kanso/vfs/Schema.ailang`). Iceweasel gets the grant at install, so the
  browser's own per-site prompt is the question the user sees. Mail Hound
  does not get it. An app without the grant is refused, and the refusal is
  logged. The peer's own claims are never trusted; only what the kernel
  reports (`SO_PEERCRED`) and what jaild or the registrar recorded at launch.
- **What the user sees.** While any capture connection is open, the Deskbar
  shows a microphone indicator, and Media lists which app is listening. When
  the last connection closes, the indicator goes away.
- **Revoking.** Media (or FileTypes or the app's settings; pick one and say
  which) can turn an app's microphone grant off. The mixer closes that app's
  open capture connection immediately.
- **Nothing more.** Mono or stereo int16 at 48 kHz, at most one stream per
  connection. The capture socket never accepts playback, and the playback
  socket never accepts capture.

**Then the code:**

- In the mixer: the capture socket, the peer check, and a ring per listener
  fed from the PipeWire capture stream.
- In cubeb: input and duplex streams for the Kanso backend. WebRTC opens a
  duplex stream for calls, so the backend has to support input and output on
  one stream with a shared clock.
- Iceweasel's mozconfig and prefs: `media.navigator.enabled` and getUserMedia
  stay on, with the per-site permission prompt kept as it is.
- **Done means:**
  - a video call in Iceweasel (for example a Jitsi test room) sends your
    voice, and the Deskbar indicator shows while the call is up;
  - turning off Iceweasel's microphone grant ends the capture at once;
  - Mail Hound, or any app without the grant, gets refused, with one log
    line.

## Rules

- `src/kanso/libs/libkanso/port/Port.h` stays untouched. Don't edit
  `docs/plan/lanes/vfs/*`.
- No PipeWire socket, `/dev/snd` or ALSA config inside any jail. Never weaken
  the jail to make sound work.
- Don't use a general IPC broker, and don't add a policy framework. It's one
  socket with one peer check.
- One function per operation, files around 2000 lines, and comments that
  state what is true.
- Commit as Ailang-author (bob@pop-os.lan), with no co-author trailer. Stage
  named files only. Don't push. Claude reviews steps 1 and 3, and the step 4
  design before any step 4 code.
- The Iceweasel rebuild takes about 2 hours, and Mail Hound's about the same.
  If a build stops on `KeyError 'ALLDEFINES'`, run the configure phase alone,
  then build. Run mach with the `CLAUDE*`, `ANTHROPIC*` and `AI_AGENT`
  environment variables unset, or it cuts its error output.

## Test on the real PC (10.42.0.240)

- Ask the user before rebooting it.
- Install with root-owned copies and keep the attributes: copy to a temp
  name, run `mimeset` on that copy for an app binary, then `mv` it into
  place. A plain `cp` drops the attributes.
- Check the path: `pw-link -l` (with `XDG_RUNTIME_DIR=/run/user/0`) shows
  only `kanso-playback → kanso-play-1-11`. Iceweasel must not appear as a
  PipeWire client.
- `/proc/<iceweasel pid>/root` has no `dev/snd`, `run/user` or
  `etc/asound.conf`.
- The PC's sound card has analog capture (`cap:0:0` through `cap:0:2`, the
  ALC889). Use a mic on the front or rear input for the step 4 test.

## Already done (not part of this brief)

- `f39aef6`: the mixer always uses PipeWire when it's installed, and
  reconnects whenever PipeWire restarts. Before this it could take the HDMI
  device exclusively during boot.
- `70d9233`: Media lists only HDMI outputs with a display, and the list
  scrolls.
