# OS_TARGET and the Kanso widget

Upstream Firefox ESR 153.5.1 is built with `OS_TARGET=Linux`
(`x86_64-unknown-linux-gnu`). `XP_KANSO` is not defined. Kanso does
not define `__KANSO__`. The widget toolkit is `kanso`
(`--enable-default-toolkit=cairo-kanso`), which defines
`MOZ_WIDGET_KANSO`.

The KansoPorts patchset adds a Kanso operating system. That side is
not applied. Native Linux code stays for processes, IPC, the sandbox,
networking, locales, gamepad, serial ports, and WebRTC. Audio is the
Kanso mixer. The UI shim is `widget/kanso` (BWindow / BView) plus the
gfx files that paint it with Skia and fontconfig.

Audio is cubeb's Kanso backend (`patches/0009-cubeb-kanso.patch`).
It writes 48 kHz stereo into `\0kanso/system/service/media_rings` and
does not open ALSA or PipeWire. The fork's `cubeb_kanso.cpp`
(BSoundPlayer) is in `patches/dropped` and is not built. G26 is the
Media Kit design; this browser does not call it.

Single-instance remoting in the fork uses Kanso ports. It is not
applied. The Linux remoting code is the GTK one, and this build is
not GTK, so a second launch of the engine is a second process. The
Deskbar launcher does not start that second process. It sends
`B_ARGV_RECEIVED` to `application/x-vnd.iceweasel`.

External protocol and MIME lookup uses the Haiku handler in
`uriloader/exthandler/haiku` (`nsOSHelperAppService`,
`nsMIMEInfoHaiku`). `OS_TARGET` is Linux and the widget is kanso, so
the Unix helper would ask GNOME GIO for a default application. Kanso
has no GIO service (`@mozilla.org/gio-service;1` is not registered).
The handler reads the preferred application with `BMimeType` and hands
the URL to `BRoster::OpenURL`. The registrar launches
`application/x-vnd.Be.URL.<scheme>` with the URL as the argument, or
passes it to the running app. The engine runs in a jail and cannot see
the other app's binary, so it must not call `BRoster::Launch` for a
link. See "Links out of a jail" in `docs/plan/SANDBOX.md` (Kanso OS).
`unix/nsGNOMERegistry.cpp` and `unix/nsMIMEInfoUnix.cpp` are not built
for this widget. `toolkit/system/gnome` stays in the tree and is not
registered.

A scheme that has a preferred application does not show the Launch
Application chooser. `SetProtocolHandlerDefaults` leaves always-ask
off when the OS has a handler, and `ContentDispatchChooser` does not
force it back on when the action is the system default and a handler
exists. A choice already stored for that scheme is left as it was. A
scheme with no preferred application still asks.

The Deskbar launcher is `application/x-vnd.Kanso-Iceweasel`. It
accepts a `be:url` argument, a bare URL, and file refs, and gives them
to the engine as `-new-tab`. The engine's application signature is
`application/x-vnd.iceweasel`. When that application is already
running, the launcher sends `B_ARGV_RECEIVED` to it. The MIME database
defaults http, https, text/html, text/xml, and application/xhtml+xml
to the launcher. A preferred application written later in FileTypes is
kept across boot. Empty, WebPositive, and pe preferences are the
shipped placeholders and are set back to Iceweasel.

WebGL uses the Linux EGL provider. `BGLView` is not in Kanso. The
fork's BGL provider is in `patches/needs-api` and is not built.

## Every file in the KansoPorts patchset

- `browser/app/profile/firefox.js` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `browser/branding/branding-common.mozbuild` — ui. Kanso widget or the gfx glue that paints it
- `browser/components/build/components.conf` — ui. Kanso widget or the gfx glue that paints it
- `browser/components/shell/ShellService.sys.mjs` — ui. Kanso widget or the gfx glue that paints it
- `browser/components/shell/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `browser/components/shell/nsKansoShellService.cpp` — ui. Kanso widget or the gfx glue that paints it
- `browser/components/shell/nsKansoShellService.h` — ui. Kanso widget or the gfx glue that paints it
- `browser/fonts/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `browser/themes/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `build/RunCbindgen.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `build/gecko_templates.mozbuild` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `build/gn_processor.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `build/gyp_includes/common.gypi` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `build/moz.configure/bindgen.configure` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `build/moz.configure/flags.configure` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `build/moz.configure/init.configure` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/base/Navigator.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/canvas/WebGLContext.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/events/ShortcutKeyDefinitions.cpp` — ui. Kanso widget or the gfx glue that paints it
- `dom/gamepad/kanso/KansoGamepad.cpp` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `dom/gamepad/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/ipc/PContent.ipdl` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/CallbackThreadRegistry.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/platforms/ffmpeg/FFmpegVulkanVideoDecoder.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/webrtc/transport/common.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/webrtc/transport/third_party/nICEr/nicer.gyp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/webrtc/transport/third_party/nICEr/src/stun/addrs-bsd.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/webrtc/transport/third_party/nICEr/src/stun/stun.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/webrtc/transport/third_party/nrappkit/nrappkit.gyp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/media/webrtc/transport/third_party/nrappkit/src/port/kanso/include/csi_platform.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/system/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/webserial/PosixSerialPlatformService.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/webserial/SerialPlatformService.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `dom/webserial/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `gfx/2d/2D.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/2d/DrawTargetSkia.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/2d/Factory.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/2d/NativeFontResourceFreeType.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/2d/NativeFontResourceFreeType.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/2d/UnscaledFontFreeType.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/2d/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `gfx/gl/GLContextBGL.h` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `gfx/gl/GLContextProvider.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `gfx/gl/GLContextProviderBGL.cpp` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `gfx/gl/GLContextProviderNull.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `gfx/gl/GLContextTypes.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `gfx/gl/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `gfx/layers/wr/IpcResourceUpdateQueue.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `gfx/skia/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `gfx/skia/skia/include/private/base/SkTArray.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/SharedFontList.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxFcPlatformFontList.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxFcPlatformFontList.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxKansoPlatformFontList.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxKansoPlatformFontList.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxPlatform.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxPlatformKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/gfxPlatformKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `gfx/thebes/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `gfx/webrender_bindings/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `image/SurfaceCache.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `image/decoders/icon/kanso/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `image/decoders/icon/kanso/nsIconChannel.cpp` — ui. Kanso widget or the gfx glue that paints it
- `image/decoders/icon/kanso/nsIconChannel.h` — ui. Kanso widget or the gfx glue that paints it
- `image/decoders/icon/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `image/decoders/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `intl/locale/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/src/base/message_loop.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/src/base/platform_thread.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/src/base/platform_thread_posix.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/src/base/process_util_posix.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/src/chrome/common/ipc_channel_posix.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/chromium/src/chrome/common/process_watcher_posix_sigchld.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `ipc/glue/GeckoChildProcessHost.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `js/src/threading/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `js/src/util/NativeStack.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `js/src/vm/DateTime.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `js/src/wasm/WasmSignalHandlers.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `layout/base/nsLayoutUtils.cpp` — ui. Kanso widget or the gfx glue that paints it
- `layout/style/nsMediaFeatures.cpp` — ui. Kanso widget or the gfx glue that paints it
- `media/ffvpx/config_unix64.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `media/libcubeb/src/cubeb.c` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `media/libcubeb/src/cubeb_kanso.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `media/libcubeb/src/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `mfbt/Assertions.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `modules/libpref/init/StaticPrefList.yaml` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `modules/libpref/init/all.js` — ui. Kanso widget or the gfx glue that paints it
- `moz.configure` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `mozglue/baseprofiler/core/ProfilerUtils.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `mozglue/baseprofiler/public/BaseProfilerUtils.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `mozglue/misc/Now.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `mozglue/misc/TimeStamp_posix.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/base/nsStandardURL.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/dns/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/protocol/http/nsHttpHandler.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/sctp/src/netinet/sctp.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/sctp/src/netinet/sctp_input.c` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/sctp/src/netinet/sctp_os_userspace.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/sctp/src/netinet/sctp_userspace.c` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/sctp/src/user_environment.c` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `netwerk/sctp/src/user_socket.c` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `python/mach/mach/site.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `python/mozboot/mozboot/base.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `python/mozboot/mozboot/bootstrap.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `python/mozboot/mozboot/kanso.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `python/mozbuild/mozbuild/configure/constants.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `python/mozbuild/mozbuild/vendor/vendor_rust.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `security/certverifier/ExtendedValidation.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `supply-chain/audits.toml` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `supply-chain/config.toml` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `testing/mozbase/mozinfo/mozinfo/mozinfo.py` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/abseil-cpp/absl/base/internal/sysinfo.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/chromium/build/config/BUILDCONFIG.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/chromium/build/config/gcc/BUILD.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/chromium/build/config/ozone.gni` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/chromium/build/toolchain/siso.gni` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/chromium/build/toolchain/toolchain.gni` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/dav1d/src/thread.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libepoxy/libepoxy/src/dispatch_common.c` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/BUILD.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/modules/desktop_capture/BUILD.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/modules/desktop_capture/kanso/screen_capturer_kanso_impl.cc` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/desktop_capture/kanso/screen_capturer_kanso_impl.h` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/desktop_capture/mouse_cursor_monitor_kanso.cc` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/desktop_capture/screen_capturer_kanso.cc` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/desktop_capture/window_capturer_kanso.cc` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/video_capture/BUILD.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/modules/video_capture/kanso/device_info_kanso.cc` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/video_capture/kanso/device_info_kanso.h` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/video_capture/kanso/video_capture_kanso.cc` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/video_capture/kanso/video_capture_kanso.h` — needs-api. not the UI shim; missing Kanso class or left on the Linux backend
- `third_party/libwebrtc/modules/video_capture/video_capture_factory.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/rtc_base/BUILD.gn` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/rtc_base/logging.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/rtc_base/physical_socket_server.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/rtc_base/platform_thread_types.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/libwebrtc/webrtc.gni` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/llama.cpp/src/llama-mmap.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/pipewire/pipewire/utils.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/glslopt/Cargo.toml` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/glslopt/glsl-optimizer/src/compiler/glsl/builtin_functions.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/glslopt/glsl-optimizer/src/util/u_endian.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/glslopt/glsl-optimizer/src/util/u_math.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/iana-time-zone-kanso/src/implementation.cc` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/lmdb-rkv-sys/.rustfmt.toml` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/mtu/src/lib.rs` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `third_party/rust/quinn-udp/src/unix.rs` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/downloads/DownloadPlatform.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/processtools/ProcInfo_kanso.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/processtools/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/RemoteUtils.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/nsKansoRemoteClient.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/nsKansoRemoteClient.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/nsKansoRemoteServer.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/nsKansoRemoteServer.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/components/remote/nsRemoteService.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/library/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/library/rust/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/modules/AppConstants.sys.mjs` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/modules/ShortcutUtils.sys.mjs` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/modules/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/moz.configure` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/system/gnome/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/system/gnome/nsGIOService.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/system/kanso/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/system/kanso/nsAlertsIconListener.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/system/kanso/nsAlertsIconListener.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/themes/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/themes/shared/popup.css` — ui. Kanso widget or the gfx glue that paints it
- `toolkit/toolkit.mozbuild` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/xre/nsAppRunner.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/xre/nsEmbedFunctions.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/xre/nsSigHandlers.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `toolkit/xre/nsXREDirProvider.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `tools/profiler/core/ProfilerUtils.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `uriloader/exthandler/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `widget/GfxInfoOperatingSystemDefs.inc` — ui. Kanso widget or the gfx glue that paints it
- `widget/ScrollbarDrawing.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/ScrollbarDrawingKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/ScrollbarDrawingKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/Theme.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/gtk/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `widget/gtk/nsWaylandDisplay.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `widget/kanso/GfxInfo.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/GfxInfo.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoAlerts.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoAlerts.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoApplication.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoApplication.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoCursor.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoCursor.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoIMEHandler.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoIMEHandler.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoKeyboard.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoKeyboard.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoUtils.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoUtils.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoView.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoView.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoWindowBuffer.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoWindowBuffer.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/NativeKeyBindings.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/NativeKeyBindings.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/ScreenHelperKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/ScreenHelperKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/components.conf` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsAppShell.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsAppShell.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsBidiKeyboard.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsBidiKeyboard.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsClipboardKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsClipboardKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsDeviceContextSpecKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsDeviceContextSpecKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsDragService.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsDragService.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsFilePicker.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsFilePicker.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsLookAndFeel.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsLookAndFeel.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsPrintSettingsServiceKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsPrintSettingsServiceKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsPrinterListKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsPrinterListKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsUserIdleServiceKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsUserIdleServiceKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsWidgetFactory.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsWidgetFactory.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsWindow.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsWindow.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/moz.build` — ui. Kanso widget or the gfx glue that paints it
- `xpcom/base/nsSystemInfo.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `xpcom/build/BinaryPath.h` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `xpcom/io/nsLocalFileUnix.cpp` — 0008. Reveal and directory Launch ask Tracker to open the host path of the download directory
- `xpcom/reflect/xptcall/md/unix/moz.build` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `xpcom/threads/nsProcessCommon.cpp` — dropped. Linux code stays; Kanso POSIX / libroot / BSD workaround comes out
- `widget/kanso/KansoAlerts.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/KansoIMEHandler.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsAppShell.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsDeviceContextSpecKanso.cpp` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsDeviceContextSpecKanso.h` — ui. Kanso widget or the gfx glue that paints it
- `widget/kanso/nsLookAndFeel.cpp` — ui. Kanso widget or the gfx glue that paints it

## Configure, which the fork keyed on the Kanso OS

These are not applied from the fork. `0002-linux-toolkit.patch`
is the replacement.

- `build/moz.configure/init.configure` sets `XP_KANSO` when the
  target kernel is Kanso. Dropped. The target kernel is Linux.
- `python/mozbuild/mozbuild/configure/constants.py` maps that kernel
  to `__KANSO__`. Dropped.
- `toolkit/moz.configure` offers `cairo-kanso` only when
  `target.os == Kanso`, and defaults audio to the kanso backend.
  Replaced: `cairo-kanso` is a Linux toolkit choice. Audio stays
  ALSA, selected in `mozconfig`.
- `build/moz.configure/flags.configure` stops passing `-pie` and
  uses `-fPIC` instead. Dropped. The Linux program stays PIE.
- `moz.configure` strip flags for the Kanso kernel. Dropped.
- `intl/locale/moz.build` in the fork points the kanso toolkit at
  the GTK locale backend. Replaced with `intl/locale/linux`, which
  reads `setlocale` and does not link glib.
