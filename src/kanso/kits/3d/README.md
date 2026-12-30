# Kanso 3D Kit

OpenGL and SDL libraries for games and 3D applications on Kanso OS.

## Contents

| Library | Version | Path | Builds |
|---------|---------|------|--------|
| OpenGL (BGLView) | — | `opengl/` | `libGL.so` |
| SDL2 | 2.28.5 | `sdl2/` | `libSDL2-2.0.so` |
| SDL3 | 3.x | `sdl3/` | `libSDL3.so` |

OpenGL provides BGLView — the Kanso native GL view class that wraps EGL
pbuffer rendering into a BView. SDL2 and SDL3 are patched for the Kanso
Haiku video and audio backends.

## Architecture

```
Game / App
    |
    v
SDL2 or SDL3  (libSDL2-2.0.so / libSDL3.so)
    |
    +-- Video: Haiku backend (BWindow + BGLView)
    |     |
    |     +-- EGL pbuffer --> glReadPixels --> BBitmap --> BView::Draw
    |     +-- Fullscreen via BScreen
    |     +-- Mouse grab via SetEventMask (B_POINTER_EVENTS)
    |
    +-- Audio: Haiku backend (BSoundPlayer)
    |     |
    |     +-- BSoundPlayer --> PipeWire (system audio daemon)
    |
    +-- Input: routed through BWindow::DispatchMessage
          |
          +-- Keyboard: B_KEY_DOWN/UP --> SDL scancodes
          +-- Mouse: B_MOUSE_MOVED --> warp-on-edge relative mode
```

SDL does **not** talk to ALSA, PipeWire, PulseAudio, or any Linux audio
API directly. All audio goes through BSoundPlayer (Kanso media kit), which
talks to PipeWire internally. All Linux audio backends are disabled at
build time.

## Building

Cross-compile with the Kanso toolchain:

```bash
# SDL2
cd src/kanso/kits/3d/sdl2
cmake -B build \
  -DCMAKE_C_COMPILER=$KANSO_BR/host/bin/x86_64-buildroot-linux-gnu-gcc \
  -DCMAKE_CXX_COMPILER=$KANSO_BR/host/bin/x86_64-buildroot-linux-gnu-g++ \
  -DCMAKE_SYSROOT=$KANSO_BR/host/x86_64-buildroot-linux-gnu/sysroot \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)

# SDL3
cd src/kanso/kits/3d/sdl3
cmake -B build \
  -DCMAKE_C_COMPILER=$KANSO_BR/host/bin/x86_64-buildroot-linux-gnu-gcc \
  -DCMAKE_CXX_COMPILER=$KANSO_BR/host/bin/x86_64-buildroot-linux-gnu-g++ \
  -DCMAKE_SYSROOT=$KANSO_BR/host/x86_64-buildroot-linux-gnu/sysroot \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Where `KANSO_BR` is `~/kanso-br` (the buildroot tree).

The built libraries install to:
- `/usr/lib/libSDL2-2.0.so.0` (SDL2)
- `/usr/lib/libSDL3.so` (SDL3)

## Porting Games to Kanso

### Quick start

Most SDL2/SDL3 games compile and run with no code changes. The typical
port is:

1. Cross-compile with the Kanso toolchain (GCC 13, same as the SDK)
2. Link against `-lSDL2 -lGL -lbe -lmedia`
3. Package with kpac-sign
4. Test on a clean release image

### What works out of the box

- OpenGL rendering (GL 4.6 Compatibility via Mesa/radeonsi)
- Windowed and fullscreen modes
- Keyboard and mouse input
- Relative mouse mode (FPS games)
- Window resize with live GL framebuffer update
- BSoundPlayer audio (SDL_mixer, SDL_audio)
- Alt+Enter fullscreen toggle
- Window close button

### What to watch out for

**Window size at startup.** Kanso clamps the initial window to fit the
screen, but the game's config may load after window creation. Launch
windowed games with explicit size flags when possible:

```bash
# Example: Sauerbraten
sauer_client -t -w683 -h384
```

If the game reads `scr_w`/`scr_h` from a config file, that happens after
`init: video` — the window is already open. Set the config to a sane
windowed size, or launch fullscreen.

**BGLView uses pbuffers, not on-screen GL.** The rendering pipeline is:
EGL pbuffer surface --> `glReadPixels` --> `BBitmap` --> `BView::Draw`.
This means:
- No hardware vsync (SwapBuffers does a
  `glReadPixels` + software blit)
- Framerate is limited by the
  `glReadPixels` copy bandwidth
- GL context is per-BGLView, managed by `LockGL`/`UnlockGL`

Games that call `glReadPixels` themselves (screenshots, etc.) work fine.
Games that assume on-screen rendering or rely on `wglSwapIntervalEXT` for
vsync will need minor adjustments.

**GL version.** Mesa reports GL 4.6 Compatibility, but `eglCreateContext`
does not request a specific version. Some GL 4.5+ functions may return
NULL from `SDL_GL_GetProcAddress`. If a game needs `glClipControl` or
other 4.5+ calls, check that it handles NULL gracefully or emulates them
in shaders (the GLES path often already does this).

**No X11/Wayland.** SDL's X11 and Wayland video backends are not used.
Games that bypass SDL and talk to X11 directly (e.g., `XOpenDisplay`)
will not work. This is rare — well-written SDL games don't do this.

**Audio is BSoundPlayer only.** Games that try to open ALSA or PulseAudio
devices directly (bypassing SDL audio) will fail. Use SDL_audio or
SDL_mixer.

**GCC 13 required.** Kanso ships one compiler. `kpac-sign.sh` refuses
to sign ELFs from clang or other GCC versions. Don't bring your own
toolchain.

**No GTK.** If a game has a GTK launcher or settings dialog, replace it
with a native BeAPI window or skip it. Qt is acceptable. See the
`kanso_no_gtk` policy.

### Linking

Minimum link flags for an SDL2 game with OpenGL:

```
-lSDL2 -lSDL2_mixer -lSDL2_image -lGL -lbe -lmedia -lm -lpthread
```

For SDL3:

```
-lSDL3 -lSDL3_mixer -lSDL3_image -lGL -lbe -lmedia -lm -lpthread
```

`-lbe` and `-lmedia` are the Kanso application and media kits. They are
always needed because the SDL Haiku backend uses BApplication, BWindow,
BGLView, and BSoundPlayer.

### Testing

1. Build a clean release image (`scripts/kanso-release.sh`)
2. Install the game package with `kpac`
3. Launch from Terminal or from a Tracker shortcut
4. Test: windowed, fullscreen (Alt+Enter), resize, close button, mouse
   grab (FPS mode), audio
5. Run as the `admin` user (not root) for PipeWire audio access

### Common port fixes

| Symptom | Cause | Fix |
|---------|-------|-----|
| No sound | Running as root | Run as `admin` (PipeWire socket is per-user) |
| No sound | Game opens ALSA directly | Use SDL_audio / SDL_mixer |
| Mouse stuck at window edge | Old B_LOCK_WINDOW_FOCUS grab | Update to patched SDL |
| Mouse super fast / jittery | Center-warp every frame | Update to patched SDL (warp-on-edge) |
| Black screen after resize | Old BGLView unbinds context | Update libGL.so (feb22c99 fix) |
| Tiny render after resize | Game doesn't call glViewport | Add a resize callback |
| Window too large at start | No size clamp | Launch with `-w` `-h` flags |
| `glClipControl` returns NULL | EGL context version | Make it optional, use shader fallback |
| Link error: `_kern_*` | Haiku kernel call | Replace with Linux syscall equivalent |
| `XOpenDisplay` fails | No X11 on Kanso | Remove X11 code path, use SDL |

### SDL_mixer / SDL_image / SDL_ttf

These companion libraries build normally against the Kanso SDL2/SDL3.
They don't use platform-specific code. Cross-compile them the same way
and install to `/usr/lib/`.

## Kanso-specific SDL changes

### Video backend (`src/video/haiku/`)

- **Mouse grab**: `SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY)`
  instead of `B_LOCK_WINDOW_FOCUS` (which traps the cursor at window
  borders)
- **Relative mouse**: warp-on-edge algorithm — tracks deltas from last
  position, only warps to center when cursor nears the window edge
  (50px margin). Absorbs the warp-back event to prevent feedback loops
- **Close button**: `QuitRequested()` sends `SDL_QUIT`, waits 100ms,
  then calls `exit(0)` to force-terminate apps that don't handle the
  event
- **Fullscreen**: Alt+Enter toggles `SDL_WINDOW_FULLSCREEN_DESKTOP`
  (SDL2) or `SDL_SetWindowFullscreen` (SDL3)
- **Transit bypass**: In relative mouse mode, `B_EXITED_VIEW` transit
  events are ignored so the cursor isn't lost when it leaves the view
  bounds during a warp

### Audio backend (`src/audio/haiku/`)

- BSoundPlayer is the only compiled audio driver
- ALSA, PipeWire, PulseAudio, JACK, OSS, ESD, NAS, SNDIO, ARTS are all
  disabled in `CMakeLists.txt`

### BGLView fix (`src/kanso/kits/3d/opengl/GLView.cpp`)

- `FrameResized` defers resize to `pendingWidth`/`pendingHeight` when
  called from the window thread (not holding LockGL)
- `SwapBuffers` picks up the pending size on the render thread and calls
  `AllocateSurface`
- `AllocateSurface` no longer unbinds the EGL context after pbuffer
  recreation — callers manage context binding via `LockGL`/`UnlockGL`

## Errata

### Known issues — 2026-12-30

1. **No hardware vsync.** BGLView renders to an EGL pbuffer, copies via
   `glReadPixels` to a `BBitmap`, then blits to the BView. There is no
   page-flip or swap-interval path. Games that target 60 fps will tear
   or drop frames depending on `glReadPixels` throughput. A future DRM/KMS
   backend for app_server could provide real swap, but that is not wired
   to BGLView yet.

2. **`eglCreateContext` does not request a GL version.** The attribute
   list is NULL, so the driver picks a default context. Mesa/radeonsi
   returns GL 4.6 Compatibility, but some GL 4.5+ function pointers
   (`glClipControl`, `glClearNamedBufferSubData`, etc.) come back NULL
   from `eglGetProcAddress`. Games that require these must treat them as
   optional or fall back to shader emulation. Fixing this means passing
   `EGL_CONTEXT_MAJOR_VERSION` / `EGL_CONTEXT_MINOR_VERSION` in
   `CreateContext()` — not yet done.

3. **Window close is `exit(0)`.** `QuitRequested()` sends `SDL_QUIT`
   then force-exits after 100ms. Games that need a clean shutdown (save
   state, flush buffers) must handle `SDL_QUIT` within that window.
   Games that ignore `SDL_QUIT` entirely (common in older titles) will
   just exit, which is the intended behavior — without this, the close
   button does nothing.

4. **SDL3 not build-tested.** All SDL3 fixes are ported from the working
   SDL2 patches but SDL3 has not been cross-compiled or run on Kanso yet.
   API differences (e.g., `SDL_SetWindowFullscreen` takes `bool` not
   flags) are accounted for in the patches.

5. **BSoundPlayer + PipeWire per-user socket.** Audio only works when the
   app runs as a user that owns a PipeWire session (typically `admin`).
   Running as root fails with `pw_context_connect failed`. This is by
   design — PipeWire is session-scoped — but it trips up developers who
   test as root over SSH. Future: a system-wide PipeWire instance or a
   BSoundPlayer fallback that opens ALSA directly.

6. **`set_mouse_position()` is IPC.** The warp-on-edge algorithm reduces
   warps from every-frame to edge-only, but each warp still round-trips
   through the input_server. Under heavy load (thousands of mouse events
   per second), the warp acknowledgment can lag. The 50px edge margin and
   4px warp-absorb tolerance handle this in practice, but a raw input
   path (evdev direct) would eliminate the IPC entirely.

7. **No multi-monitor.** BGLView and the SDL Haiku backend assume one
   screen (`BScreen(this)`). Fullscreen always uses the primary display.
   Multi-monitor support requires app_server DRM/KMS work first.

8. **SDL_mixer / SDL_image / SDL_ttf not included.** These companion
   libraries are not in the 3d kit yet. They build from upstream source
   against the Kanso SDL without patches. Add them when needed.

9. **Resize during GL rendering can flash.** The deferred resize
   (`pendingWidth`/`pendingHeight`) applies at the next `SwapBuffers`.
   Between the window frame growing and the pbuffer catching up (one
   frame later), the game renders at the old size. The old-size frame
   is stretched or cropped by the BView blit. This is a one-frame
   artifact and usually not visible at interactive frame rates.
