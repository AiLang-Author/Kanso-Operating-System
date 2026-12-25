# Brief: the webcam, for video calls in Iceweasel and for native apps

## The goal

A USB webcam plugged into the PC works in a video call in Iceweasel:
Teams on the web, Google Meet, Zoom's web client, Discord on the web,
Jitsi. Native Kanso apps (CodyCam, Cortex) see the camera through the
Media Kit. The browser never gets the camera device. It asks a service,
and the service checks the user's grant.

Teams has had no native Linux client since 2022. Zoom's and Discord's
Linux builds need X11 or Wayland, which Kanso does not run. On Kanso,
"video calls work" means getUserMedia in Iceweasel. One path covers all
of them.

## What is live (2026-12-22)

The Phenom has UVC, kanso-camera is serving the Logitech, and the
microphone list is names only. What is still unbuilt is in
`docs/plan/GROK_WEBCAM_FINDINGS.md`.

## The shape: the same as audio

```
UVC webcam -> kernel V4L2 (/dev/video0)
           -> kanso-camera  (session scope, the signed-in account)
                |- frame ring over a socket -> Iceweasel (libwebrtc "kanso" capture)
                '- BMediaNode "Camera"      -> CodyCam, Cortex
```

This is the microphone design (`docs/plan/SANDBOX.md`, section "Audio",
as revised in eda1ac1) applied to video. Where this brief says "same as
the microphone", that section is the rule.

## The work, in order

### 1. Kernel

- New fragment `config/buildroot/board/kanso/qemu-x86_64/linux-camera.fragment`,
  added to `BR2_LINUX_KERNEL_CONFIG_FRAGMENT_FILES` in
  `kanso_qemu_x86_64_defconfig`:
  `CONFIG_MEDIA_SUPPORT=y`, `CONFIG_MEDIA_USB_SUPPORT=y`,
  `CONFIG_MEDIA_CAMERA_SUPPORT=y`, `CONFIG_VIDEO_DEV=y`,
  `CONFIG_USB_VIDEO_CLASS=y`, `CONFIG_USB_VIDEO_CLASS_INPUT_EVDEV=y`.
  Built in, not modules: the image loads no modules at boot for this.
- Check after `make linux-rebuild` that the final `.config` has them. A
  fragment line that a missing dependency drops is silent.
- **Done means:** the user's webcam on the PC gives `/dev/video0` and
  `/dev/video1` (UVC makes a metadata node too), and
  `v4l2-ctl --list-formats-ext` (or the step 2 `--list` mode) shows
  MJPEG and YUYV sizes. The image rebuild is the user's call: ask before
  rebooting the PC.

### 2. kanso-camera, the service

One program, `src/kanso/servers/media/camera/`: a root-owned binary
started by the session scope of kanso-svc, running as the signed-in
account, beside media_server and media_presenter
(`docs/plan/GROK_SESSION_MEDIA.md`). PID 1 gives that account
`/dev/video*` at sign-in and on switch user, and takes it back at
sign-out.

kanso-camera is the camera's only door for jailed apps and for every
client that wants the grant, the indicator, and revoke: Iceweasel, and
native apps through the Camera node. A jail never has `/dev/video*`. An
unjailed program of the account owns the device node and can open V4L2
itself, the same way it can open ALSA. That is the session-media design
(owner decision, 2026-12-24), not a hole: an unjailed program already is
that account (`docs/plan/SANDBOX.md`, "Who is asking").

Changing the owner of `/dev/video*` does not close a descriptor that is
already open. When the account leaves the glass (switch user, sign-out),
kanso-camera stops with the rest of that session's media stack, so its
streams close and the camera light goes off. A background session never
keeps the camera.

- **Devices.** inotify on `/dev` for `video*` (we run no udev). For each
  node, `VIDIOC_QUERYCAP`; keep the ones with `V4L2_CAP_VIDEO_CAPTURE`,
  skip metadata nodes. `VIDIOC_ENUM_FMT`, `VIDIOC_ENUM_FRAMESIZES`,
  `VIDIOC_ENUM_FRAMEINTERVALS` give the mode list. The stable id comes
  from `bus_info`. The display name comes from `usb.ids`
  (`/usr/share/hwdata/usb.ids`, then `/usr/share/misc/usb.ids`, then
  `/usr/share/usb.ids`), the USB ID Repository list Devices already
  reads. Vendor plus product, so 046d:0821 is
  `Logitech, Inc. HD Webcam C910`. The kernel card string is kept when
  the id is not in the list. Two cameras with the same name get the USB
  serial on the end. A microphone uses this same list. `LIST` on
  `\0kanso/system/service/media_capture` (media_presenter) replies
  `DEV <id> <name>` and does not open the PCM. A webcam's mic id is the
  camera's bus path, and its name is the usb.ids product, so 046d:0821
  is `Logitech, Inc. HD Webcam C910` on both lists. A jack with no USB
  id keeps its card name (`alsa-<card>-<pcm>`). `OPEN` is refused until
  the capture ring exists.
- **Capture.** `VIDIOC_S_FMT`, `VIDIOC_REQBUFS` with `V4L2_MEMORY_MMAP`,
  4 buffers, `VIDIOC_STREAMON`, epoll on the fd, `VIDIOC_DQBUF` /
  `VIDIOC_QBUF`. Prefer MJPEG at 1280x720 30 fps: YUYV at that size
  does not fit USB 2 bandwidth on most cameras.
- **Decode.** MJPEG through libjpeg-turbo (`tjDecompress2` or the
  `jpeg_*` API into YUV planes) to I420. YUYV converts to I420 directly.
  One output format, I420, for every client. Buildroot has
  `BR2_PACKAGE_JPEG_TURBO`.
- **Time.** Camera frames carry `CLOCK_MONOTONIC` (the driver's
  timestamp when `V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC` is set). Microphone
  samples carry the device position. A recorder or a call converts with
  the presenter's TimeSource, whose real time is monotonic. The Camera
  node stamps its buffers in performance time.
- **Open only while wanted.** The device opens when the first granted
  client starts a stream and closes when the last one stops, so the
  camera's light means someone is really receiving frames. Same as the
  microphone.
- **The frame ring.** One `memfd` per open stream, passed with
  `SCM_RIGHTS`: a header (write index, width, height, stride, format)
  and N frame slots (start with 3). The service writes a slot, then
  advances the index with a release store and wakes the client through
  an eventfd that came with the memfd. A slow client misses frames; the
  service never waits for a client.
- **The socket.** `\0kanso/system/service/media_camera`, a
  `service_listen_system` socket like `media_rings`. Requests are text
  lines: `LIST`, `OPEN <device id> <width> <height> <fps>`, `CLOSE`.
  Nothing else. The reply to `OPEN` is the mode actually chosen and the
  memfd plus eventfd.
- **Status.** `\0kanso/system/service/media_camera_status` carries text
  lines (which app has which camera open) for Deskbar and Media. No
  frames.

### 3. Who may use the camera

Same as the microphone, with one new verb.

- The capability is `camera`, a grant row per principal, separate from
  `microphone`. A call needs both, and the user can grant one without
  the other.
- `SO_PEERPIDFD` on accept, then the cgroup and the root-owned
  executable behind that handle, matched to the catalog id. Check that
  the handle is still alive after the reads. `session-<uid>` and `jail-*`
  stay root-owned. The registrar signature is not an identity.
- The grant check is `CAPCHECK` on the FileTree socket with the peer's
  pidfd (`docs/plan/SANDBOX.md`, "Audio"). kanso-camera does not open
  Postgres.
- One open stream per principal per camera. A second `OPEN` from the
  same principal gets the existing ring.
- `REVOKE` means re-check every open stream and close the ones that now
  fail. Media calls `Cap_Revoke`, then sends `REVOKE`.
- Deskbar shows a camera indicator while any stream is open. Media lists
  the app and has the revoke button.
- No jail gets `/dev/video*`, `/dev/media*` or `/sys/class/video4linux`.
  Never add them to make a call work.

### 4. Iceweasel

- mozconfig: drop `--disable-webrtc`. Keep `--enable-audio-backends=kanso`.
- A third Linux backend in libwebrtc, next to the V4L2 and PipeWire ones
  in `third_party/libwebrtc/modules/video_capture/linux/`:
  - `device_info_kanso.cc`: `LIST` on the socket fills the device and
    capability list.
  - `video_capture_kanso.cc`: `OPEN`, map the ring, a thread that waits
    on the eventfd and hands each slot to `IncomingFrame` as I420 with
    the frame's timestamp.
  - `video_capture_linux.cc` and `device_info_linux.cc` pick the kanso
    backend first. The V4L2 one stays compiled and finds no devices in
    the jail, which is correct.
  - The moz.build changes those files need.
- Prefs stay as Firefox ships them: getUserMedia on, the per-site camera
  prompt on. The prompt's "Allow" is the site's permission inside the
  browser. The Kanso grant is the browser's permission on the system.
  Both must say yes.
- The microphone is step 4 of `GROK_CUBEB_MIXER.md`. Build it in the same
  browser build if it is ready; the camera does not wait for it.

### 5. The Media Kit node

Not built. Recommended: one system node in `media_server`, which passes
the consumer's identity through to kanso-camera.

- The node lives in a media add-on inside `media_server` (decision 7
  merged the add-on server into it). This is the upstream shape: one
  system node, `GetVideoInput` returns it, Cortex shows one Camera, and
  the default pick by format (below) has a node to find.
- On `Connect`, `media_server` knows the consumer's team (the team id
  travels on every port, MEDIA_DESIGN question 1 (a)). The node takes
  that team's pidfd and sends it with its `OPEN` on the camera socket.
  kanso-camera checks that pidfd, not `media_server`'s, through
  `CAPCHECK` (`docs/plan/SANDBOX.md`, "Audio"). An app without the grant
  is refused even though `media_server` asked for it.
- kanso-camera's reply (the ring memfd and eventfd) goes to the
  consumer. Frames go from kanso-camera to the app. `media_server`
  routes and never touches a frame.
- Each consumer has its own stream, so `REVOKE` closes only the
  consumers that now fail.
- `media_server` runs as the account, like the apps it serves. kanso-camera
  accepts a forwarded pidfd only when its own peer is a system service
  (CAPCHECK checks that too). A peer that sends no consumer pidfd is
  checked as itself. The uid 0 shortcut in `Identity.cpp` never covers
  this path.

Set aside: a producer node created in each app's own team. It keeps the
grant, but `GetVideoInput` would make a node in every caller, so Cortex
shows one Camera per app and `media_server`'s default pick has no
registered node to find.

Iceweasel does not use the node. It opens the camera socket itself
(step 4).

The node is `B_BUFFER_PRODUCER | B_PHYSICAL_INPUT`, format
`B_MEDIA_RAW_VIDEO` / `B_YCbCr420`, and its buffers come from the same
ring. It answers `GetLatency` with the measured time from the driver's
timestamp to the ring write. `media_server` picks the default video
input by that format, not by the name "Camera".

## Rules

- `src/kanso/libs/libkanso/port/Port.h` stays untouched. Don't edit
  `docs/plan/lanes/vfs/*`.
- No PipeWire camera nodes, no xdg portal, no D-Bus, no udev. libcamera
  is not in this brief: it matters for built-in Intel IPU6 laptop
  cameras and can sit under kanso-camera later without a client
  noticing.
- Don't weaken the jail to make a call work. Don't add a policy
  framework. One socket, one peer check, one grant.
- One function per operation, files around 2000 lines, comments that
  state what is true.
- Commit as Ailang-author (bob@pop-os.lan), no co-author trailer, stage
  named files only, don't push. Claude reviews step 2 and step 3 before
  step 4.
- The Iceweasel build takes about 2 hours. Run mach with `CLAUDE*`,
  `ANTHROPIC*` and `AI_AGENT` unset.

## Test

- On the PC (10.42.0.240), after the user has rebooted it onto the new
  kernel:
  - `/dev/video0` exists; kanso-camera `LIST` names the camera and its
    MJPEG modes.
  - A test client with the grant gets 30 fps at 1280x720; one without it
    is refused with one log line.
  - `/proc/<iceweasel pid>/root/dev` has no `video*`.
- In Iceweasel: https://webcamtests.com shows the picture; a Jitsi test
  room (meet.jit.si) shows your video to a second device; Teams on the
  web joins a test call with video.
- Revoking the camera in Media stops the picture at once, and the camera
  light goes off.
- In QEMU: `-device qemu-xhci -device usb-host,vendorid=0x....,productid=0x....`
  passes the webcam through for development.

## Later (not this brief)

- Screen sharing (`getDisplayMedia`): the same service shape, fed from
  app_server instead of a camera. Teams users need it soon after video.
- libcamera for built-in laptop cameras.
- Camera controls (exposure, focus) through `VIDIOC_S_CTRL`, as BControllable
  parameters on the node.
