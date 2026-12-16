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

## What is missing today (checked on the PC, 2026-12-16)

- **The kernel has no video support.** `CONFIG_MEDIA_SUPPORT`,
  `CONFIG_VIDEO_DEV` and `CONFIG_USB_VIDEO_CLASS` are not in any
  fragment. A plugged-in webcam gets no `/dev/video*`. Its microphone
  does appear, because `CONFIG_SND_USB_AUDIO=y`.
- **Iceweasel is built with `--disable-webrtc`**
  (`BROWSER-kanso/src/firefox-153.5.1/mozconfig` line 14). No site can
  ask for the camera or the microphone. The microphone design (step 4 of
  `GROK_CUBEB_MIXER.md`) needs this changed too.
- **Nothing owns the camera.** No service opens it, grants it, or hands
  frames to apps.

## The shape: the same as audio

```
UVC webcam -> kernel V4L2 (/dev/video0)
           -> kanso-camera  (the only process that opens /dev/video*)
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

One root-owned program, `src/kanso/servers/media/camera/`, started by
kanso-svc. It is the only process that opens `/dev/video*`.

- **Devices.** inotify on `/dev` for `video*` (we run no udev). For each
  node, `VIDIOC_QUERYCAP`; keep the ones with `V4L2_CAP_VIDEO_CAPTURE`,
  skip metadata nodes. `VIDIOC_ENUM_FMT`, `VIDIOC_ENUM_FRAMESIZES`,
  `VIDIOC_ENUM_FRAMEINTERVALS` give the mode list. The device name comes
  from `card` in `v4l2_capability`, the stable id from `bus_info`.
- **Capture.** `VIDIOC_S_FMT`, `VIDIOC_REQBUFS` with `V4L2_MEMORY_MMAP`,
  4 buffers, `VIDIOC_STREAMON`, epoll on the fd, `VIDIOC_DQBUF` /
  `VIDIOC_QBUF`. Prefer MJPEG at 1280x720 30 fps: YUYV at that size
  does not fit USB 2 bandwidth on most cameras.
- **Decode.** MJPEG through libjpeg-turbo (`tjDecompress2` or the
  `jpeg_*` API into YUV planes) to I420. YUYV converts to I420 directly.
  One output format, I420, for every client. Buildroot has
  `BR2_PACKAGE_JPEG_TURBO`.
- **Time.** Each frame carries the buffer's `timestamp` (the driver uses
  `CLOCK_MONOTONIC`; check `V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC`) converted
  to the media clock that audio uses, so a call can keep picture and
  sound together.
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
- `Cap_Check` through `CapabilitiesAPI`. kanso-camera does not open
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

- kanso-camera registers a `BMediaNode` "Camera", kind
  `B_BUFFER_PRODUCER | B_PHYSICAL_INPUT`, format `B_MEDIA_RAW_VIDEO`,
  `B_YCbCr420`. Native apps connect with BMediaRoster as on BeOS.
- Buffers come from the same ring, not a second copy. The node answers
  `GetLatency` with the measured time from the driver's timestamp to the
  ring write, so Cortex shows a real number, as the audio mixer now does.
- Native apps go through the same grant check as the browser.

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
