# Brief: media, GPU and audio belong to the signed-in session

Owner decision (2026-12-24): OpenGL, audio, video and the encoders are not
locked to root. They run per session: admin, user1 and so on. Root keeps the
machine services that need it and nothing else.

## What is wrong today (seen on the real PC, 10.42.0.240)

- The machine-scope kanso-svc runs `media_server`, `media_presenter`,
  `kanso-audio-policy` and `pipewire` as root
  (`src/kanso/init/Schema.ailang` service rows, `run_as 'root'`,
  `XDG_RUNTIME_DIR=/run/user/0`).
- PipeWire's socket is `/run/user/0/pipewire-0` inside a 0700 root directory.
  `src/kanso/servers/media/AudioGraph.cpp:583` hard-codes `/run/user/0`.
- `/dev/dri/card1`, `/dev/dri/renderD128` and every `/dev/snd/*` node are
  `crw------- root root`. The admin account is in no device group.
- Session programs (Deskbar, Tracker, Iceweasel, Telegram) run as the account
  with `XDG_RUNTIME_DIR=/run/user/<uid>`. They can open neither the render
  node nor the sound devices, and they can't reach PipeWire.
- Reported at the same time: Telegram doesn't start, and YouTube in Iceweasel
  hangs (it used to play in QEMU). Check both against this first.

## Target

1. **Session media stack.** pipewire, pipewire-pulse (Iceweasel and Telegram
   speak the Pulse protocol), media_server, media_presenter and
   kanso-audio-policy move to the session scope of kanso-svc. They run as the
   signed-in account, with `XDG_RUNTIME_DIR=/run/user/<uid>`. AudioGraph
   takes the runtime directory from the environment and drops the hard-coded
   `/run/user/0`.
2. **Devices follow the active session.** Init gives the active session's uid
   the render node(s), the DRM card app_server needs, `/dev/snd/*` and
   `/dev/video*`. It does this at session start and on switch user, and on
   sign-out or switch it takes them back. Use Init's existing session code
   (`Sess_Begin`, the switch path, `/run/kanso/active-uid`); devices that
   appear later (USB audio, webcam) get the same owner at coldplug or hotplug
   time.
   - One owner at a time: no world-writable nodes and no shared group that
     every account is in. A session in the background must not keep the
     microphone or the camera.
   - A chown does not close a descriptor that is already open. Taking the
     nodes back is not enough on its own: when a session leaves the glass,
     its session-scope media stack (PipeWire, the presenter, kanso-camera)
     stops or closes its device descriptors. Test 4 checks this with the
     camera light and the capture PCM, not only with `ls -l`.
   - kanso-camera moves to the session scope with the rest of this stack.
     It is the camera's door for jailed apps and for clients that need the
     grant (`docs/plan/GROK_WEBCAM.md`, step 2).
3. **Jails stay as strict as they are.** A jailed app (Iceweasel, a store
   CLI) gets the session's Pulse socket and the render node only through the
   jail's existing grant path. Don't widen jail_share, and don't add a
   general device pass-through. Microphone and camera stay behind
   kanso-camera and audio policy.
4. **Build configs.** Check that the buildroot defconfig builds and installs
   what this needs on the hardware we have (AMD GCN/Hawaii on the PC,
   virtio/bochs in QEMU):
   - pipewire-pulse
   - Mesa radeonsi and r600 plus llvmpipe, EGL/GLES
   - VA-API (mesa gallium va)
   - FFmpeg encoders and decoders (h264, vp8/vp9, opus, aac), as media_server
     and Iceweasel use them

   Report what was missing rather than silently adding a large package set.

## Rules

- No root fallback. If the session stack fails, the session has no sound and
  the log says why. Never quietly start PipeWire as root again.
- Don't move app_server, input_server, net_server, registrar or accounts in
  this change.
- Code style: one function per operation, files around 2000 lines, no library
  shell-outs, comments state what is true.
- Don't commit others' files. Don't touch `Port.h`, `docs/plan/lanes/vfs/*`
  or the submodules.
- Test on the mule (QEMU, port 2224), never on the PC. Don't reboot the PC.

## Tests (report each in docs/plan/SESSION_MEDIA_REPORT.md)

1. As admin: `pw-cli info 0` and `pactl info` answer. `ls -l /dev/dri /dev/snd`
   shows admin as owner. `ps -o user,args` shows no root pipewire or
   media_server.
2. Iceweasel plays a YouTube video with sound. Telegram starts.
3. A GL client (eglinfo or a small GLES test) runs as admin on the render
   node in QEMU with virtio-gpu, and llvmpipe works without it.
4. Switch user to user1: the devices move to user1, admin's background
   session loses them, and audio plays in user1's session. Switch back.
5. Sign out: the nodes return to root 0600.
6. A jailed app without the grant can't open `/dev/snd/*` or the Pulse
   socket.
