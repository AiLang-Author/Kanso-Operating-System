# BVideoCapture

**Header:** `<VideoCapture.h>`  
**Library:** `kanso_media` (static, linked into consumers)  
**Since:** Kanso R5

Camera capture through the system camera service. Delivers RGB32 frames
via push (callback) or pull (polling) model. Reports the associated
PipeWire audio source so apps can pair video with a microphone using
`BMediaRecorder`.

---

## Data Structures

### video_capture_mode

```cpp
struct video_capture_mode {
    uint32  width;
    uint32  height;
    uint32  fps;
    char    fourcc[8];   // e.g. "YUYV", "MJPG"
};
```

One supported mode advertised by a camera device.

### video_capture_info

```cpp
struct video_capture_info {
    char    id[64];       // V4L2 node name, e.g. "video0"
    char    name[128];    // human-readable device name
    char    serial[64];   // USB serial (may be empty)
    BObjectList<video_capture_mode, true> modes;
};
```

Describes one camera device and its supported modes. Returned by
`ListSources()`.

### video_capture_format

```cpp
struct video_capture_format {
    uint32      width;
    uint32      height;
    uint32      fps;
    color_space pixelFormat;  // always B_RGB32 after conversion
};
```

The negotiated format after `Open()`.

---

## Class: BVideoCapture

### Constructor

```cpp
BVideoCapture(const char* name);
```

Creates a capture instance. `name` is used for the reader thread name.
The camera is not opened yet.

### Destructor

```cpp
virtual ~BVideoCapture();
```

Calls `Close()` if still open.

### InitCheck

```cpp
status_t InitCheck() const;
```

Returns `B_OK` after a successful `Open()`, or the error from the last
failed operation.

---

## Device Enumeration

### ListSources

```cpp
static status_t ListSources(BObjectList<video_capture_info, true>& into);
```

Queries the camera service for all connected camera devices. Each entry
includes the device ID, name, and supported modes.

Returns `B_OK` on success, `B_NAME_NOT_FOUND` if the camera service is
not running.

**Example:**
```cpp
BObjectList<video_capture_info, true> cameras;
if (BVideoCapture::ListSources(cameras) == B_OK) {
    for (int32 i = 0; i < cameras.CountItems(); i++) {
        printf("Camera: %s (%s)\n",
            cameras.ItemAt(i)->name,
            cameras.ItemAt(i)->id);
    }
}
```

---

## Opening and Closing

### Open

```cpp
status_t Open(const char* deviceId, uint32 width, uint32 height, uint32 fps);
```

Opens a camera device. `deviceId` is the `id` field from
`video_capture_info` (e.g. `"video0"`). The camera service negotiates the
closest supported mode.

After open, `Format()` returns the actual format and `AudioSource()`
returns the PipeWire node name of the associated USB microphone (if any).

Returns `B_OK` on success. Possible errors:
- `B_NAME_NOT_FOUND` -- camera service not running
- `B_NOT_ALLOWED` -- camera rejected the request
- `B_NO_MEMORY` -- mmap failed

### Close

```cpp
void Close();
```

Stops capture if running, releases the camera device and all resources.

### IsOpen

```cpp
bool IsOpen() const;
```

---

## Capture Control

### Start

```cpp
status_t Start();
```

Starts the reader thread. Frames are delivered via `FrameHook` and
available via `CurrentFrame()`.

### Stop

```cpp
status_t Stop();
```

Stops the reader thread. Blocks until the thread exits.

### IsRunning

```cpp
bool IsRunning() const;
```

---

## Frame Delivery

### Push Model: SetFrameHook

```cpp
typedef void (*FrameHook)(void* cookie, BBitmap* frame, bigtime_t timestamp);

void SetFrameHook(FrameHook hook, void* cookie);
```

Sets a callback invoked on the reader thread for each new frame. The
`frame` bitmap is owned by BVideoCapture -- do not delete it. Copy it
if you need it beyond the callback.

`timestamp` is microseconds from `CLOCK_MONOTONIC`.

**Example:**
```cpp
static void
on_frame(void* cookie, BBitmap* frame, bigtime_t timestamp)
{
    BView* view = static_cast<BView*>(cookie);
    BWindow* window = view->Window();
    if (window->Lock()) {
        view->DrawBitmap(frame, view->Bounds());
        window->Unlock();
    }
}

capture->SetFrameHook(on_frame, myVideoView);
capture->Start();
```

### Pull Model: CurrentFrame

```cpp
status_t CurrentFrame(BBitmap* into, bigtime_t* timestamp = NULL);
```

Copies the most recent frame into `into`. Thread-safe.

Returns:
- `B_OK` -- frame copied
- `B_WOULD_BLOCK` -- no frame received yet
- `B_NO_INIT` -- camera not open
- `B_BAD_VALUE` -- `into` is NULL

---

## Format and Audio

### Format

```cpp
const video_capture_format& Format() const;
```

Returns the negotiated capture format. `pixelFormat` is always `B_RGB32`.

### AudioSource

```cpp
const char* AudioSource() const;
```

Returns the PipeWire node name of the USB microphone associated with this
camera, or `NULL` if none found. Use with `BMediaRecorder` for audio.

---

## Architecture

```
App (CodyCam, MediaRecorder, etc.)
  |
  +-- BVideoCapture ---- camera service (Unix socket + shared memory ring)
  |                        '-- V4L2 -> I420 frames -> eventfd notification
  |
  '-- BMediaRecorder --- PipeWire (audio capture)
       '-- AudioSource() links the USB mic to the camera
```

BVideoCapture talks to `kanso-camera` over an abstract Unix socket. The
camera service captures V4L2 frames into a shared-memory ring buffer
(3 slots, I420 format). BVideoCapture maps this read-only, polls the
eventfd, and converts I420 to RGB32 in the reader thread using integer
arithmetic.

---

## Thread Safety

- `ListSources()` is thread-safe (temporary connection).
- `CurrentFrame()` is thread-safe (protected by `BLocker`).
- `SetFrameHook()` should be called before `Start()` or after `Stop()`.
- The `FrameHook` callback runs on the reader thread -- keep it fast.

---

## See Also

- `BSoundPlayer` -- audio playback via PipeWire
- `BMediaRecorder` -- audio capture via PipeWire
- `BMediaFile` / `BMediaTrack` -- media file reading and writing
