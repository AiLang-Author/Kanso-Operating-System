# Findings: webcam and microphone on the Phenom

Checked 2026-12-22 on the Phenom, root@10.42.0.240. This is a record of
what is running and what is not built. It is not a work order.

The design briefs stay where they are:

- `docs/plan/GROK_WEBCAM.md` — camera service, Iceweasel capture, Media Kit node
- `docs/plan/GROK_CUBEB_MIXER.md` step 4 — microphone permission and ring
- `docs/plan/SANDBOX.md`, section "Audio" — grant, indicator, revoke

`GROK_WEBCAM.md` still opens with "What is missing today (checked on the
PC, 2026-12-16)". That section is stale. The kernel has UVC, kanso-camera
is serving frames, and the capture list is live. The shape in that brief
is unchanged.

Nothing here is committed. Nothing has been pushed.

## Decisions already made

- kanso-camera is the camera's door for jailed apps and for every client
  that wants the grant, the indicator, and revoke. Since 3b93408c
  (`docs/plan/GROK_SESSION_MEDIA.md`, owner decision 2026-12-24) PID 1
  gives `/dev/video*` and `/dev/snd/*` to the signed-in account, and the
  media stack, kanso-camera included, runs as that account. An unjailed
  program of the account can open the device itself. A jail cannot. No kernel
  webcam API, no Be conference API, no PipeWire camera node, no xdg
  portal, no D-Bus, no udev, no libcamera in this pass.
- Iceweasel uses a libwebrtc "kanso" capture on the camera socket.
  `getUserMedia`'s site prompt and the Kanso camera grant are both
  required. WebRTC encode, ICE, and SRTP stay in the browser.
- CodyCam and Cortex use a `BMediaNode` "Camera"
  (`B_BUFFER_PRODUCER | B_PHYSICAL_INPUT`, `B_YCbCr420`) fed from the
  same ring. `media_server` only routes buffers.
- Camera and microphone stay separate grants. Picture without sound
  stays possible. Opening one device does not open the other.
- Camera frames carry `CLOCK_MONOTONIC`. Microphone samples carry the
  device position. A recorder or a call converts with the presenter's
  TimeSource, whose real time is monotonic. The Camera node stamps its
  buffers in performance time.
- The Logitech C910 on this PC is one USB device with both. The kernel
  already splits it: V4L2 for the camera, USB audio for the mic
  (`CONFIG_SND_USB_AUDIO`). kanso-camera does not open the sound device.
  The mixer is the only process that opens a capture PCM.
- A page or app that says "default" uses the Media preference. A per-call
  menu can pick another mic (a Blue Bottle, the motherboard jack) and
  leave the webcam mic closed. The picker shows the usb.ids name and
  selects by the stable id.
- CodyCam stays a recorder and preview. It is not a softphone. Telegram
  does not go through Iceweasel.

## Verified live, 2026-12-22

Processes left running:

| pid | command |
| --- | --- |
| 890 | `/usr/bin/media_server` |
| 2128 | `/usr/bin/pipewire -c /run/user/0/kanso-pipewire.conf` |
| 16151 | `/usr/bin/media_presenter` |
| 29392 | `/tmp/kanso-camera` |

`LIST` on `\0kanso/system/service/media_capture` (SOCK_SEQPACKET):

```
DEV alsa-SB-0 ALC889 Analog
DEV alsa-SB-1 ALC889 Digital
DEV alsa-SB-2 ALC889 Alt Analog
DEV usb-0000:00:12.2-1 Logitech, Inc. HD Webcam C910
END
```

`OPEN` on that socket replies `ERR list only`. The list does not call
`snd_pcm_open` and does not touch the PipeWire capture stream. A refused
peer gets `ERR peer`. Listing names is not the microphone grant.

`LIST` on `\0kanso/system/service/media_camera` names the same device:

```
DEV usb-0000:00:12.2-1 Logitech, Inc. HD Webcam C910
```

then one `MODE` row per format, size, and fps, then `END`. The offered
set includes MJPEG 1280x720 at 30 fps and YUYV 640x480 at 30 fps, plus
the other sizes the C910 enumerates.

## The device

Logitech 046d:0821, serial F8505D90, bus `usb-0000:00:12.2-1`, UVC at
`usb 1-1`. Four interfaces: 1.0 and 1.1 are USB audio, 1.2 and 1.3 are
UVC. The USB manufacturer and product strings are empty, so the kernel
name `UVC Camera (046d:0821)` is useless as a label.

ALSA cards: 0 is `SB` (HDA ATI SB / ALC889), 1 is HDMI and has no
capture, 2 is the webcam mic (`U0x46d0x821`, PCM `02-00`, capture only,
kernel string `USB Audio`).

Names come from the USB ID Repository file `usb.ids`, the same file the
Devices app already parses. Lookup order: `/usr/share/hwdata/usb.ids`,
then `/usr/share/misc/usb.ids`, then `/usr/share/usb.ids`. The host file
is version 2024-03-18, 728227 bytes. `046d` / `0821` is
`Logitech, Inc. HD Webcam C910`. Product 0821 is looked up under the
current vendor. An unknown id keeps the kernel string. Two cameras with
the same name get the USB serial appended. The parser is
`src/kanso/servers/media/camera/UsbIds.cpp`, linked into kanso-camera
and media_presenter.

The file is on the Phenom at `/usr/share/hwdata/usb.ids` and in the
image overlay. A running image does not pick the overlay up until the
next image build. usbutils is not in the image because it depends on
udev.

The stable id is the V4L2 bus path, not the label. For this Logitech the
camera id and the mic id are the same string, `usb-0000:00:12.2-1`.
Both lists publish the product name with no extra "mic" word. A picker
tells camera from mic by which socket it read. A jack with no USB id
keeps `alsa-<card id>-<pcm>` (`alsa-SB-0`, `alsa-SB-1`, `alsa-SB-2`).
One capture PCM on a USB card uses the bus id. More than one capture
PCM on that card would be `busId-pcm<device>`. HDMI is omitted because
its capture count is 0.

Capture-only lines in `/proc/asound/pcm` have three ` : ` fields, not
four. The parser reads the capture count from any field after the name.

## What already works

- The kernel exposes `/dev/video0` and `/dev/video1` for this camera.
- `/tmp/kanso-camera` (pid 29392) is the running service. It loaded
  usb.ids. `LIST` returns the Logitech name above. The image binary
  `/usr/bin/kanso-camera` was not replaced and is not the process that
  is running. The CodyCam allow-list entry is in the `/tmp` binary.
  The live gate is that pidfd/exe allow list. `Cap_Check` is in-process
  AILANG only. kanso-camera does not open Postgres. uid 0 skips the
  cgroup check.
- A 30 second picture was written to `/users/admin/Desktop/camera.mov`
  (admin:admin, about 2.8 MB). Earlier probe the same day: 29.91 s,
  449 frames, 1280x720 MJPEG, about 15 fps because that is the real
  frame gap on `CLOCK_MONOTONIC`. The file has no audio track. The
  container is QuickTime (`mov`). AVI was dropped: the Phenom's ffmpeg
  4.4 avi writer rewrites a 1/1000000 time base and stuffs empty frames.
  `/usr/bin/ffmpeg` is not installed. The writer is the Media Kit demux
  plugin, not a shell-out.
- CodyCam's record path opens the camera socket itself and does not
  need the Media Kit node. `B_YUV420` bitmap stride is not planar I420.
  The encoder is fed the ring bytes.
- Documents under `/users` and `/shared` that do not fit one FileTree
  socket write (1 MiB) used to go through the kernel view. That path is
  replaced by `OPENFD` (see `GROK_WEBCAM_CLEANUP.md`). `/sandboxes` stays
  socket-only. The 2.8 MB clip on the Phenom was saved by the older path.
  The Phenom was not updated for `OPENFD`.
- `media_presenter` (pid 16151) serves the capture list from
  `capture_list_start()` in `Engine.cpp`, for both the PipeWire and
  ALSA backends. The previous binary is
  `/usr/bin/media_presenter.pre-capture` (2452624 bytes, 2026-12-22
  03:11) and was not overwritten. Restarting the presenter blips
  playback. It was restarted three times while the list was being
  fixed. PipeWire and `media_server` were left up.
- `PipeWireBackend` still opens one stream named `kanso-capture` on
  whatever PipeWire picks. It does not consult this list.

## Source that is not what the Phenom is running

- `MediaServerApp.cpp` maps `VIDEO_INPUT` to `gVideo` and does not let a
  node named "Camera" replace the audio input. That change is source
  only. The running `media_server` is still pid 890 and was not rebuilt.
  Do not restart it to pick this up. A restart blips audio.
- There is no `BMediaNode` class named Camera. CodyCam's window still
  calls `GetVideoInput` and reports that a webcam is required when that
  fails.
- Iceweasel's mozconfig
  (`src/kanso/apps/iceweasel/mozconfig` line 14) still has
  `--disable-webrtc`. `--enable-audio-backends=kanso` stays. Firefox
  source for the kanso capture backend is not unpacked. The object tree
  at `~/kanso-wt/BROWSER-obj` is an older cairo-haiku tree and is not a
  shipped build. A rebuild is about two hours and has not been started.
- The Media preference window
  (`src/kanso/preferences/media/MediaViews.cpp`) has one "Audio input:"
  menu. It calls `SetAudioInput` on a dormant node. It does not list
  the capture `DEV` lines, and it has no Video input menu.
- Telegram Desktop 7.1.3 is already signed and published (channel
  2026.4, sha256 `4b153a0f023f039fa7edf63552bf99aae83d63a57e23e149f7ad2a908e16bd4a`).
  Calls use `tg_owt` inside the app. The stock build tree is
  `/data/sandboxes/telegram` on the Phenom. Pointing Iceweasel at the
  camera socket does not give Telegram a camera. Do not sign that
  package again.

## Not built

These are the gaps between the live lists and a webcam in a browser or
in CodyCam. Order below is dependency, not a schedule.

1. **Microphone audio.** `OPEN` is refused. Still absent: the capture
   ring, the microphone grant, the presenter opening the chosen PCM
   through PipeWire only while a granted listener is connected, the
   Deskbar indicator, and `REVOKE`. Status would be
   `\0kanso/system/service/media_capture_status` with no audio on it.
   Samples are mono or stereo int16 at 48 kHz and carry the device
   position. A call converts that to the camera's monotonic time with
   the presenter's TimeSource. The cubeb step 4 test text still says to use the ALC889 front
   or rear jack. That test does not cover this webcam's mic. The 30
   second clip has no audio.
2. **Camera node for native apps.** A producer fed from the existing
   ring, registered so `GetVideoInput` returns it, without taking
   `AUDIO_INPUT`. CodyCam's window, Cortex, and any other
   `BMediaRoster` video client wait on this. The file writer that
   produced `camera.mov` can stay.
3. **CodyCam's window.** The rewrite is the preview from that node, a
   device menu fed by the two `LIST` sockets, and a record that can add
   the chosen mic on the monotonic clock. It is not a new app. The
   still-image window can stay.
4. **Iceweasel.** Drop `--disable-webrtc`. Add libwebrtc
   `device_info_kanso` / `video_capture_kanso`: `LIST` and `OPEN` on
   `media_camera`, map the ring, deliver I420 with the frame timestamp.
   The V4L2 backend stays compiled and finds nothing in the jail. Add
   cubeb kanso input, and duplex on one stream, once the mic ring
   exists. Prefs stay as Firefox ships them. Picture does not require
   the mic. A call does. Both grants are required.
5. **Telegram and any other native WebRTC app.** Each one links its own
   stack (`tg_owt` for Telegram) and needs its own client of these two
   sockets, then a new build. The published 7.1.3 package keeps behaving
   as it does now until that build exists and has been tested.
6. **Media preferences.** The Audio input menu should list the capture
   names and store the chosen id as the default. A Video input menu
   does the same for cameras. Per-app routes (Iceweasel on one mic,
   SoundRecorder on another) can land on that window later. Choosing a
   name does not open the device.
7. **SoundRecorder.** It uses `GetAudioInput` and keeps the motherboard
   default until that default follows the capture list.

## Uncommitted tree

On `/home/bob/kanso-wt/main`, not committed:

- Modified: `docs/plan/GROK_WEBCAM.md`, `docs/plan/GROK_CUBEB_MIXER.md`,
  `src/kanso/apps/codycam/CMakeLists.txt`, `CodyCam.cpp`, `CodyCam.h`,
  `src/kanso/kits/media/presenter/Engine.cpp`,
  `src/kanso/libs/libkanso/fs/vfs_session.cpp`, `vfs_session.h`,
  `src/kanso/servers/media/CMakeLists.txt`, `MediaServerApp.cpp`
- New: `src/kanso/apps/codycam/RecordClip.cpp`, `RecordClip.h`,
  `src/kanso/kits/media/presenter/CaptureList.cpp`, `CaptureList.h`,
  `src/kanso/servers/media/camera/` (service, usb.ids parser, ring)

## Constraints a later plan should keep

- Do not reboot the Phenom. Do not kill QEMU. Do not use `pkill`. Kill
  only a pid whose cmdline was just confirmed.
- Do not restart `media_server` (pid 890) or `media_presenter`
  (pid 16151) unless the change requires it. A presenter restart blips
  playback. A second presenter fights `media_rings`. If a new presenter
  crash-loops, restore `/usr/bin/media_presenter.pre-capture` and let
  kanso-svc exec it.
- Do not replace `/usr/bin/kanso-camera` with the `/tmp` binary unless
  that is an explicit step. Do not leave two listeners on
  `media_camera`.
- Do not give a jail `/dev/video*`, `/dev/media*`, `/dev/snd`, or
  `/sys/class/video4linux`.
- Do not start the Iceweasel rebuild until the plan says to. Source is
  not unpacked.
- Do not sign Telegram 7.1.3 again. A second sign is `KPAC_ERR_META`.
- Compile for the Phenom from `build-guest` (Buildroot toolchain). The
  host `build/` tree links host glibc and host libavcodec and will not
  run on the Phenom. Guest flags are `-O2 -march=x86-64 -mtune=generic
  -msse2` and the `-mno-sse3 -mno-ssse3 -mno-sse4.1 -mno-sse4.2
  -mno-avx -mno-avx2 -mno-sse4a -mno-3dnow -mno-3dnowa` set. Do not match
  `-mno-sse3` as `-msse3`.
- Commit as Ailang-author (bob@pop-os.lan) only when asked. Named files
  only. Do not push unless asked.
