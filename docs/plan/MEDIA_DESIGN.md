# MEDIA-001: media core design

Phase 1 only. No `media_server`, no add-on, no kernel sound in this change.
The seven decisions are picked in "Decisions taken" at the end. G27 can
start from that section. Playback in that lane waits on this one.

The recommendation, argued below and repeated at the end: carry `(team, port)`
on every media control port; move buffer bytes on a memfd ring with an eventfd
doorbell; keep Kanso's node graph, and put only the device edge on PipeWire
or straight on ALSA, one backend at a time; take the master clock from that
device's position; split playback ffmpeg into demux, decode and resample
workers. Do not make every Kanso node a PipeWire node.

## What was measured

Prototype: `src/kanso/tools/media-proto/` (`buffer_bench.c`, `Makefile`,
`run_matrix.sh`, raw log `RESULTS.txt`). Two processes, one memfd, 48 kHz
stereo float, 8 slots. The producer is paced with `clock_nanosleep` on
`CLOCK_MONOTONIC`. The stamp is taken immediately before the publish; the
consumer stamps immediately after the wait. Latency is that difference.
Jitter is the absolute inter-arrival error against the nominal period
(5.333 ms at 256 frames, 21.333 ms at 1024). Percentiles are nearest-rank
on the sorted samples after the first 32. CPU is `getrusage` user+system
over wall, percent of one core. Scheduler was `SCHED_OTHER`
(`sched_getscheduler` returned 0). `RLIMIT_RTPRIO` was 0, so FIFO was not
available. Buffers were not `mlock`ed and threads were not pinned.

Paths:

| Name | What it is |
|---|---|
| `msg` | Question 2 (a). Samples live in the memfd. One `SOCK_SEQPACKET` message per buffer carries the slot index. That is the steady state of `kanso::ipc::SendToPort` on a cached connection, not a copy of the audio. |
| `eventfd` | Question 2 (b). SPSC slot ring, release store of the write index, `eventfd` doorbell. |
| `futex` | Same ring, `FUTEX_WAKE` instead of eventfd. |
| `poll` | The AOS codec-worker wait. Consumer `nanosleep`s 1 ms while the ring is empty (`mp3_worker.c`). Producer full-wait is 0.5 ms (`demux_worker.c`). Indices here are atomics; the AOS header uses plain `uint64` stores. |
| `byte` | Same as eventfd or poll, but the payload is stored one byte at a time, as `cr_write_record` does. |

Host: pop-os, Linux 7.2.15, 8 cores, PREEMPT_DYNAMIC. Not the guest.

Every run delivered every buffer (`consumer_gaps=0`, sample count matches
`seconds * 48000 / frames`, off by at most one because the last period still
starts inside the window). Exit status 0.

### Not measured (do not read these tables as that)

- Nothing in QEMU. The shared guest (port 2223) was not booted. No
  `CONFIG_SND`, no ALSA device, no guest scheduler.
- No 60 s run under the parallel build. Loaded runs are 20 s. Idle runs
  are 60 s.
- No `SCHED_FIFO`, no rtkit, no `mlock`, no CPU pinning.
- The 1024-frame runs with `--load` off are not a quiet baseline. Other
  work on this host pushed `machine_busy_pct` to 52–83% (loadavg 3.9–7.1).
  The clean doorbell comparison is the 256-frame, load-off block
  (machine 13–17% busy for msg/eventfd/futex; the poll run in that block
  was already 43% busy).
- The byte-copy runs were started with load off, but loadavg was still
  ~22 and the machine was 100% busy from the compile that had just
  stopped. They are not a quiet CPU comparison.
- The load is a parallel `gcc -O2` of 16 synthetic translation units
  (4000 functions each, `make -j8` clean rebuild loop under
  `/tmp/kanso-media-proto-load`). It is not a Kanso tree build. It did
  saturate the machine: every `--load` run reports `machine_busy_pct=100`
  and `load_alive_at_end=1`, loadavg about 25.
- No PipeWire, no ALSA, no real codec in the timed path. This measures
  the wake-up, not a decoder and not the device.
- No video-sized frames. A 1080p BGRA frame is 8 MB; see the AOS ring note.

### Results

Microseconds. `cpu` is producer+consumer, percent of one core.

256 frames, 60 s, no extra load from this bench (the fair doorbell comparison):

| Path | Busy % | Latency p50 / p99 / max | Jitter p50 / p99 / max | CPU % |
|---|---:|---|---|---:|
| msg | 16.8 | 51.4 / 129.1 / 2349 | 31.5 / 230.1 / 5327 | 1.80 |
| eventfd | 12.7 | 44.7 / 112.1 / 370 | 37.2 / 168.9 / 2990 | 1.60 |
| futex | 13.5 | 46.8 / 114.6 / 534 | 39.0 / 155.2 / 1024 | 1.58 |
| poll | 42.5 | 535.0 / 1652.5 / 7098 | 122.9 / 2551.6 / 6640 | 2.33 |

1024 frames, 60 s, host already busy (not a quiet baseline):

| Path | Busy % | Latency p50 / p99 / max | Jitter p50 / p99 / max | CPU % |
|---|---:|---|---|---:|
| msg | 51.8 | 33.7 / 221.4 / 2834 | 23.0 / 2697 / 5632 | 0.39 |
| eventfd | 80.9 | 19.3 / 631.3 / 10639 | 28.8 / 3357 / 10652 | 0.22 |
| futex | 73.4 | 24.2 / 449.5 / 2828 | 15.3 / 2327 / 5891 | 0.26 |
| poll | 82.5 | 560.3 / 1803.8 / 5208 | 106.8 / 3102 / 6389 | 0.98 |

256 frames, 20 s, parallel gcc, machine 100% busy:

| Path | Latency p50 / p99 / max | Jitter p50 / p99 / max | CPU % |
|---|---|---|---:|
| msg | 26.3 / 962.0 / 5467 | 8.9 / 4881 / 7835 | 0.97 |
| eventfd | 14.5 / 316.8 / 2757 | 9.9 / 5333 / 15404 | 0.73 |
| futex | 20.5 / 758.4 / 7074 | 19.4 / 3826 / 7056 | 0.76 |
| poll | 611.6 / 1317.3 / 3518 | 16.3 / 2146 / 3229 | 1.17 |

1024 frames, 20 s, same load:

| Path | Latency p50 / p99 / max | Jitter p50 / p99 / max | CPU % |
|---|---|---|---:|
| msg | 29.3 / 129.0 / 1400 | 20.6 / 4992 / 6386 | 0.28 |
| eventfd | 15.4 / 250.2 / 8351 | 21.8 / 4708 / 9712 | 0.23 |
| futex | 17.7 / 145.8 / 2834 | 18.1 / 5216 / 9350 | 0.22 |
| poll | 506.8 / 2330.5 / 11947 | 37.5 / 2629 / 11270 | 0.97 |

Latency histogram, quiet 256-frame eventfd (11219 samples after warmup),
buckets not cumulative: none below 5 µs, 10 in 5–10, 314 in 10–20, 5643 in
20–50, 4608 in 50–100, 617 in 100–200, 27 in 200–500, none at or above
500 µs. The msg run on the same block had 3 samples at or above 1 ms (max
2.3 ms). Poll's largest bucket is 0.5–1.0 ms (4656 of 11219), which is the
1 ms sleep, not the scheduler.

Byte copy, 10 s, host still hot (busy 100%, not quiet): eventfd 256 p50
21 µs, CPU 0.76%; poll 256 p50 615 µs, CPU 1.16%. At 2 KB and 8 KB the
byte loop did not separate from `memcpy` above the noise. It would matter
for an 8 MB video frame. Audio periods do not prove it is fine for video.

Reading the numbers: on a quiet host the doorbell is about 50 µs median
and about 100–130 µs at p99, under 2% of one core, for all three real
wake-ups. eventfd has the best tail (max 370 µs quiet, p99 317 µs under
the compile). futex matches it when the host is quiet and is worse under
the compile (p99 758 µs). The socket message is in the same band when the
host is quiet and worse under the compile (p99 962 µs). The AOS poll is
the outlier: median about 0.54 ms, ten times a doorbell, and about five
times the wake-ups (54k voluntary switches in 60 s against 11k). Under the
compile, every path's inter-arrival p99 is several milliseconds, on the
order of one 256-frame period. That miss is `SCHED_OTHER` on a saturated
machine, not the difference between a socket and an eventfd. A 256-frame
period is 5.3 ms. A 50 µs wake-up is not the latency budget. The period,
and whatever quantum the device owner adds, is the budget.

## Facts this design rests on

Checked in the tree, not assumed:

- `media_node`, `media_source` and `media_destination` carry a `port_id`
  and no team (`MediaNode.h`, `MediaDefs.h`). `media_source.port` must be
  the owning node's port. `media_destination.port` may differ (a node has
  more than one port; `PortPool`).
- The kit's `SendToPort` in `DataExchange.cpp` calls `write_port_etc`.
  `write_port_etc` returns `B_BAD_PORT_ID` for an unknown id and for a
  `find_port` proxy (`port.cpp`). Cross-process send is
  `kanso::ipc::SendToPort(team, port, ...)`, a cached `SOCK_SEQPACKET` to
  `\0kanso/<uid>/<pid>/<port>`. There is no global port namespace
  (`IPC_TRANSPORT.md` sections 1 and 6).
- `find_port` of a published name installs a local proxy whose
  `get_port_info.team` is the server pid. Writing that proxy still returns
  `B_BAD_PORT_ID`. So today's kit cannot reach `media_server` either.
- `clone_area` of an id this process does not own returns `B_BAD_VALUE`.
  `find_area` searches this process only. Sharing is `memfd` plus
  `kanso_area_import`. `BBuffer`'s register path asks media_server for an
  area id and then `clone_area`s it (`Buffer.cpp`). `BTimeSource`'s client
  constructor `find_area`s `__timesource_buf_<id>` and clones it
  (`TimeSource.cpp`). Both fail across processes today.
- `TimeSourceTransmit` is one page: 128 triples of `(realtime, perftime,
  drift)` plus three atomics (`TimeSource.cpp`). `PublishTime` appends a
  triple. `PerformanceTimeFor` / `RealTimeFor` extrapolate with the last
  drift. Drift must be > 0. The time-source area is created `B_FULL_LOCK`.
  `RealtimeAlloc` uses `B_LAZY_LOCK`, in upstream and in the port. The
  lane text says RealtimeAlloc locks memory; the code does not.
- `system_time` and `snooze` use `CLOCK_MONOTONIC` (`time.cpp`).
- `set_thread_priority` maps `>= B_FIRST_REAL_TIME_PRIORITY` (100) to
  `SCHED_FIFO`, level `min + (priority - 100)`, and ignores `EPERM`
  (`Thread.cpp`). `B_REAL_TIME_PRIORITY` is 120. `B_AUDIO_PLAYBACK` from
  `suggest_thread_priority` is 115, so it asks for FIFO. `B_VIDEO_PLAYBACK`
  is 20, which stays `SCHED_OTHER`. On this host the request fails: rtprio
  rlimit is 0.
- `BMediaEventLooper` passes lateness (`RealTime() - waitUntil`) into
  `HandleEvent`. The run mode (`B_DROP_DATA`, `B_INCREASE_LATENCY`,
  `B_DECREASE_PRECISION`, `B_OFFLINE`) is the node's reaction. Default
  priority for that looper and for `SoundPlayNode` is `B_URGENT_PRIORITY`
  (110), which is also a FIFO request.
- media_server and media_addon_server are two processes. The add-on server
  loads dormant flavors so a bad add-on does not kill the roster.
  media_server drops a team's nodes when it hears `B_SOME_APP_QUIT`
  (`media_server.cpp`, `AppManager::_CleanupTeam`). The registrar already
  watches teams with a pidfd (`TeamWatch`).
- `BSoundPlayer` builds a `SoundPlayNode` in the app and connects it to
  the mixer through `BMediaRoster`. `BGameSoundDevice` does the same with
  `GameProducer` (`GetAudioMixer` then `Connect`). `play_sound` uses the
  roster. None of them open the device.
- MIDI audio is the same mixer: `BSoftSynth` constructs a `BSoundPlayer`.
  MIDI bytes are not media buffers. `BMidiLocalProducer` `write_port`s the
  event to `BMidiConsumer::fPort`, which is a `port_id` with no team
  (`MidiConsumer.h`, `_reserved[2]`). `midi_server` tracks endpoints and
  devices; it does not move samples.
- The ffmpeg plugin upstream is about 9000 lines across 29 files. It loads
  in-process via `PluginManager::load_add_on`. G27 part A is that plugin,
  plus `raw_decoder` and `au_reader`, and it is on hold.
- Host desktop PipeWire, from `pw-metadata -n settings` on this machine,
  not from Kanso: rate 48000, quantum 1024, min-quantum 32, max-quantum
  2048, force-quantum 0. 1024 frames is 21.3 ms. That is the host's
  current quantum, not a measured Kanso latency. Device delay on top of
  the quantum was not measured.
- Package sizes below are `dpkg` installed-size on this Ubuntu host, in
  KiB. They are not the buildroot image. They are an order of magnitude.

## The AOS candidate

Read as a primary design, from
`~/Ailang-Self-Hosting-/MediaCenter/Codec/` and
`~/Ailang-Self-Hosting-/Librarys/Media/`.

What it gets right, and what Kanso should take:

- One process per decoder, linking upstream `libavcodec` and nothing else
  of ffmpeg's pipeline. About 260 lines each, the same loop copied.
  Updates of the codec stay upstream.
- Demux is its own process (`demux_worker.c`, libavformat) writing one
  packet ring per stream.
- The clock that schedules pictures is the audio device, not the CPU
  timer. `MediaClock_HWTimeNS` is `samples_out * 1e9 / rate`.
  `CLOCK_MONOTONIC_RAW` is only `MediaClock_DriftNS`.
- Nodes are a graph of processes joined by rings (`Library.NodeGraph`).
  The presenter runs on the ALSA period, and a video frame is shown when
  `pts_ns <= hw_ns`.
- Backpressure is the ring being full. Workers do not take a clock tick.
  The comment in `ailang_codec_abi.h` that says they respond to clock
  ticks is not what the workers do.

What it gets wrong, checked in the sources:

- Rings are `/dev/shm/ailang_codec_<id>_{pkt,frm}`, mode `0666`. CLAUDE.md
  forbids a filesystem name for shared memory. Kanso rings are
  `memfd_create`, sealed against grow/shrink (`F_SEAL_GROW|F_SEAL_SHRINK`,
  not `F_SEAL_WRITE` — both sides write the header), passed once with
  `SCM_RIGHTS` on the control socket. No unlink, no world-readable name,
  no collision if two sessions pick the same id.
- `write_pos` and `read_pos` are plain `uint64_t` with no atomic and no
  barrier, in the header and in `Library.CodecRing`. On x86 an aligned
  64-bit store does not tear, but the compiler can reorder the index
  store ahead of the payload, and the C abstract machine is a data race.
  The index store has to be a release after the bytes are visible; the
  index load has to be an acquire before the bytes are read.
- There is no doorbell. The decoder sleeps 1 ms when the packet ring is
  empty. Demux sleeps 0.5 ms when the ring is full, and gives up after
  one second. The prototype's poll column is that wait: median about
  0.54 ms, forever, plus the scheduler. A futex or an eventfd is the
  fix. The poll is not acceptable for the audio period.
- Positions are stored modulo capacity, with one byte reserved so full
  and empty differ. A record has to fit in `capacity - 1`. Default
  capacity is 4 MB. One 1920×1080 BGRA frame is 8.3 MB, so the video path
  cannot carry a decoded frame inline. Audio periods (2 KB or 8 KB) fit.
  Video frames should be their own memfds; the ring record holds the
  size, the `pts_ns` and an index, and the fd is passed once when the
  pool is created. Same shape as a `BBuffer`, not a byte copy.
- The payload copy is one byte at a time. For a 2 KB period the
  prototype could not see it over the doorbell. Do not copy an 8 MB
  frame that way. `memcpy` the two contiguous spans of a wrapping ring.
- `mp3_worker` resamples to 48000 Hz stereo s16 inside the decoder.
  `MediaClock` hardcodes 48000. The user's own split says resample is its
  own node. The worker should emit the codec's native PCM and rate. The
  device rate is whatever the backend opened. 48000 is the default, not
  a constant in the ABI.
- `pts_ns` is not absolute on the hardware clock. `demux_worker`'s
  `pts_to_ns` converts the container timebase and returns 0 for
  `AV_NOPTS_VALUE`. `MediaClock_PTStoNS` is what adds a session origin,
  and the C workers do not call it. Keep the ring value stream-relative.
  The presenter adds the session start on the media clock when it
  decides a frame is due. A worker should not know the crystal.
- `samples_out` advances by what `snd_pcm_writei` accepted, which is
  ahead of the DAC by the buffer delay. The master position should be
  the hardware pointer (`snd_pcm_status`, frames written minus
  `snd_pcm_delay`), so a change in buffer depth does not move the
  picture. A constant delay is the node's latency, which Kanso already
  has a field for.

### How Kanso objects map

| Kanso | Proposed |
|---|---|
| `BMediaRoster` connection | One memfd ring for the bytes, plus the two control ports as `(team, port)`. Not a PipeWire link for an internal edge. |
| `BBufferGroup` | The slots of that ring, for fixed-size audio. For video, a pool of memfds indexed from the ring. The group is created when the roster connects, and the fds move once, not per buffer. |
| `BBufferProducer::SendBuffer` / `CONSUMER_BUFFER_RECEIVED` | Publish a slot and write the eventfd. The control port does not carry the buffer. |
| `BTimeSource` | The existing `TimeSourceTransmit` page, filled by the presenter from the device position. Clients map it with `kanso_area_import`, not `find_area`. |
| `BMediaNode` control port | Stays a port, with a team. Codec workers do not grow a Kanso port. The decoder node in front of them does, and it owns their pidfds. |
| `BMediaFile` / `BMediaTrack` | Stay in-process for convert, metadata and a single frame. Playback does not go through them. |
| System mixer, output | Services. The mixer is a Kanso node. The output is the presenter backend. |
| App nodes (`BSoundPlayer`, `GameProducer`) | Stay in the app. They connect to the mixer as they do now. |

PipeWire sits as one presenter backend, beside an ALSA backend. It does
not sit under both, and it is not the graph. "Under both" would mean the
ALSA backend is actually pipewire-alsa, which puts the daemon back on the
path that was supposed to be direct. Don't.

## 1. Control messages across processes

### (a) Carry the team on every port

`media_node`, `media_source` and `media_destination` already have reserved
words (`_reserved_[3]`, `_reserved_media_source_[2]`,
`_reserved_media_destination_[2]`). Put `team_id` in the first reserved
word. Struct sizes stay the same, so flattened commands do not move.
`live_node_info` embeds `media_node`, so it comes along.

Files: `libs/include/kanso/media/MediaNode.h`, `MediaDefs.h`; the kit
wrapper in `kits/media/DataExchange.cpp`; the call sites that only have a
port today. Counted: the wrapper plus about 30 `SendToPort(...)` call
sites in `BufferProducer.cpp`, `BufferConsumer.cpp`, `MediaRoster.cpp`,
`TimeSource.cpp`, `request_data.cpp`, and about 10 direct `write_port`
calls in `MediaRoster.cpp`, `TimeSource.cpp`, `DormantNodeManager.cpp`,
`MediaNode.cpp` that name another team's port. Places that fill
`media_node::Node()`, `media_source` and `media_destination` set the team
to `getpid()` for a local node and to the remote team when the roster
returns the node. On the order of 15 kit files, a few hundred lines. Not
a rewrite. Servers don't exist yet; they are written against this from
the start.

Cost: one extra integer on a message that is already a socket send. No
added latency, no added CPU. Complexity is mechanical. Risk is missing a
call site, which fails closed (`B_BAD_PORT_ID`), and a zero team on a
message that was built before the field existed. Everything rebuilds.
There is no binary compatibility to keep, and the lane says so.

CLAUDE.md: this is the transport that `IPC_TRANSPORT.md` already
specified. `BMessenger` already stores `(team, port)`. No new namespace,
no shim.

Recommendation: do this.

### (b) Media-scoped global ids

media_server hands out ids that map to `(team, port)`. The kit resolves
them. A `port_id` by itself becomes an address again, inside the media kit.

Files: a table in media_server, a cache in the kit, and the same call
sites as (a) unless the wrapper intercepts `write_port`. Intercepting
`write_port` is a shim: those ids are not ports. `write_port` cannot
forward, by design, including on a `find_port` proxy.

Does it break "no global port namespace"? It is not a kernel table, so it
is not the thing section 6 forbids by name. It breaks the rule that
section is protecting: a `port_id` alone is not an address, because two
processes mint the same integers (port ids start at a random offset, they
are not globally unique). A media-global id would be a second id space
pretending to be a `port_id`. That is shoehorning.

Cost: a server round-trip on a cache miss, a stale entry when a team
dies, and a debugger that lies. Latency of a hit is the same as (a).
Complexity and risk are higher than (a) for no gain.

Recommendation: no. A cache from `(team, port)` to a connected socket
already exists inside `SendToPort` (LRU 64). That is the right cache.

### (c) media_server relays every control message

The server already relays roster operations (instantiate, connect, start).
Those stay. This option is about peer traffic: late notice, format
change, and, if question 2 (a) won, `CONSUMER_BUFFER_RECEIVED`.

Files: a relay table in media_server, and the kit sends to the server
instead of to the peer. Smaller diff than (a) at the call sites, larger
in the server. Every running graph depends on the server process.

Cost: an extra hop on every control message (two socket crossings instead
of one). For connect/start that is noise. For a buffer message it is the
data path, and the prototype says a hop is ~50 µs quiet and up to about
a millisecond at p99 under load, per hop. One process also becomes the
failure domain for a graph that Kanso deliberately made peer-to-peer.
CPU concentrates on the server.

CLAUDE.md: legal, but it builds a broker the transport doc avoided.
media_server "already knows every node" is true for membership and false
as a reason to touch every buffer.

Recommendation: no for peer traffic. Yes, unchanged, for roster RPCs.

### Other

Making each node a `BLooper` and using `BMessenger` reuses (a), because a
messenger is already `(team, port, token)`. It also pulls `BMessage`
flattening onto the realtime thread. Kanso used raw ports to avoid that.
Keep raw `SendToPort` for node control. `BMessage` stays the roster API,
which is already how `QueryServer` works.

## 2. The buffer data path

### (a) Memfd buffers and a message per buffer

Kanso's model with the area id replaced by a memfd. media_server (or the
producer, once) passes the memfd. Each buffer is still a
`consumer_buffer_received_command`: a `media_buffer_id` plus a
`media_header`, on the consumer's control port.

Files: `Buffer.cpp`, `BufferGroup.cpp`, `SharedBufferList.cpp`,
`BufferProducer.cpp` (`SendBuffer`), `BufferConsumer.cpp` (the
`CONSUMER_BUFFER_RECEIVED` case), and the server's `BufferManager`, which
today clones an `area_id`. The register RPC has to carry an fd
(`SendToPort` already takes fds). On the order of 6 kit files plus the
new server. A few hundred lines once the server exists.

Cost, from the `msg` column: quiet p50 51 µs, p99 129 µs, max 2.3 ms, 1.8%
of a core. Under the compile, p99 962 µs, max 5.5 ms. The audio bytes are
not copied; the message is a few hundred bytes (`media_header` is the
bulk). The cost is the wake-up and, worse, sharing the control port with
the data path. A format change sits behind a buffer, or a buffer sits
behind a slow control handler. Kanso has this inversion already.
Complexity is the lowest of the three, because it is the upstream shape.
Risk is the tail under load, and the port queue as a hidden buffer.

CLAUDE.md and `IPC_TRANSPORT.md` allow it (memfd, `SendToPort`). The
master plan's IPC-009 says media bytes should be an eventfd and a ring,
not a socket stream. A `SEQPACKET` per buffer is a socket stream of
notifications. It is not forbidden. It is the option IPC-009 asked this
lane to reconsider.

Recommendation: no for the steady-state audio and packet path. Keep a
one-shot message for the rare events (format change, late notice, end of
stream).

### (b) A memfd ring per connection, eventfd or futex

One ring per roster connection. Control stays on the ports from question 1.
Fixed audio uses a slot ring (the prototype). Variable compressed packets
use a byte ring with the same doorbell and with release/acquire indices,
which is the AOS layout repaired.

Files: a small ring helper next to the media kit (not a new public Kanso
class); `SendBuffer` and the consumer's buffer handler stop using
`CONSUMER_BUFFER_RECEIVED` for the bytes; connect-time still negotiates
the format and passes the memfd and the eventfd once. `BBuffer` can stay
as the in-process view of a slot, so nodes that call `BufferReceived` do
not all get rewritten. That adapter is the risky part: it has to recycle
the slot when the node recycles the `BBuffer`. On the order of one new
type plus the same producer/consumer files as (a). Similar size, more
care.

Cost, eventfd, quiet 256: p50 45 µs, p99 112 µs, max 370 µs, 1.6% of a
core, no sample at or above 1 ms. Under the compile: p50 15 µs, p99 317
µs, max 2.8 ms. futex is tied when the host is quiet (p99 115 µs, max
534 µs) and worse under the compile (p99 758 µs, max 7.1 ms). eventfd is
also readable from the port's epoll set, so a node can wait for control
and for a buffer with one `epoll_wait`. A futex is not pollable
(`IPC_TRANSPORT.md` open question 2). That decides it: eventfd, not futex.

Complexity is higher than (a) because of the recycle adapter and the
memory-ordering rules. Risk is a missed wake or a recycle race, which the
prototype does not cover (it has no Kanso node, only a consumer that
returns the slot). The give-up in the bench exists because a consumer
that exits while slots are held blocks the producer; a real node that
dies is the same bug, and question 6's pidfd has to break the ring, not
leave the peer in `FUTEX_WAIT`.

CLAUDE.md: memfd, eventfd, futex for the index wait if we ever need it.
No area id, no `/dev/shm`. This is the IPC-009 path.

Recommendation: yes. eventfd. One ring per connection.

### The AOS ring, as it stands

Measured as `poll`. Median latency is the sleep: 535 µs quiet, 612 µs
under the compile, 560 µs at 1024 frames even on a busy host. p99 is
1.3–2.3 ms. Wake-ups are ~900/s instead of ~187/s. CPU of the consumer
roughly doubles versus a doorbell. The 1 s full-ring timeout in demux is
a dropped stream, not backpressure.

Taking the AOS shape means taking the repaired ring: memfd, atomics,
eventfd, `memcpy`, stream-relative `pts_ns`, video frames by reference.
It does not mean compiling those workers unchanged.

## 3. Who mixes, and who owns the device

Image, host `dpkg` installed-size, KiB, not the Kanso image:

- ALSA: `libasound2t64` 1171, `libasound2-data` 197. About 1.4 MB.
- PipeWire as a session, the pieces a desktop backend needs:
  `pipewire` 143, `pipewire-bin` 2267, `libpipewire-0.3-0t64` 1159,
  `libpipewire-0.3-common` 715, `libpipewire-0.3-modules` 4360,
  `libspa-0.2-modules` 4153, `wireplumber` 687. Sum 13484 KiB, about
  13 MB. JACK compat adds `pipewire-jack` 654 and `libspa-0.2-jack` 198.
  Bluetooth adds `libspa-0.2-bluetooth` 1519. None of this is in the
  Kanso defconfig today. `CONFIG_SND` is off. There is no ALSA in the
  image and no audio device in QEMU.
- ffmpeg, either way: `libavcodec60` 16237, `libavformat60` 2848,
  `libavutil58` 1152, `libswresample4` 197. About 20 MB. Workers do not
  duplicate that if they link the shared library. Ten copies of a 260-line
  main do not move the image. One binary with the codec name on argv is
  still the right packaging, so a bug fix in the loop is one file.

### (a) Kanso mixer plus exclusive ALSA

The presenter opens `hw:` the way app_server opens the framebuffer.
Nobody else plays. Linux apps get `EBUSY`.

Files: a new presenter (ALSA open, period thread, hw pointer), the system
mixer node, kernel fragment `CONFIG_SND` and `CONFIG_SND_HDA_INTEL`,
`BR2_PACKAGE_ALSA_LIB`, `run-qemu.sh` `-device intel-hda -device
hda-duplex` and the wav audiodev the phase-2 test already describes.
No PipeWire. The kit's public API does not change beyond questions 1 and
2. New code is the server and one add-on, on the order of the upstream
multi_audio node plus the mixer, not a kit rewrite.

Latency: we pick the period. 256 frames is 5.3 ms; two periods in the
device is about 10.7 ms of buffering before userspace. That number is
arithmetic, not a measurement — this lane did not open a PCM. The
userspace wake-up on top of it is the ~50 µs from question 2. No second
graph, no quantum we don't control.

CPU: one thread blocked in `snd_pcm_writei` / poll on the PCM fd.
Complexity is the lowest device option. Risk is device policy we would
then own ourselves: unplug, sample rate, Bluetooth, and every Linux app.

CLAUDE.md: this is "app_server owns the glass" applied to the PCM. It
fits the rule as written. It fights the reason the user raised PipeWire:
DAWs, NLEs and anything that speaks PipeWire or JACK cannot open the
device.

### (b) ALSA `dmix` / `plug`

The presenter opens `plug` or `dmix`. Other ALSA clients share the device.

Files: the same presenter as (a), different `snd_pcm_open` arguments, plus
an asoundrc in the image. Small.

Latency: dmix adds its own period and an extra copy. Typically another
period on top of (a). Not measured here. The pointer dmix shows is not
the DMA pointer, so it is a bad master clock: the crystal is behind a
plugin buffer whose depth moves.

CPU: an extra mix in the plugin. Complexity is low. Risk is the clock,
and the feature set: no Bluetooth, no JACK, no per-app routing. A Linux
app that uses PipeWire on the host (this machine runs `pipewire-pulse`)
is not an ALSA dmix client.

CLAUDE.md: fine, and the wrong trade. Sharing the device by pretending it
is exclusive inside a plugin is the sort of shim the guide tells us not
to build.

Recommendation: no.

### (c) The output node is a PipeWire client

PipeWire owns the device. Our presenter is one playback stream and one
capture stream. PipeWire mixes that stream with Firefox, a DAW, a
Bluetooth headset. Our mixer still mixes Kanso nodes into the one stream
we send. Two mixers. Cortex shows only ours.

Files: the presenter talks `pw_stream` instead of `snd_pcm`. Buildroot
gains pipewire and a session manager (wireplumber, or a smaller static
policy if we refuse Lua — that is a decision, and it is most of the
13 MB). AOS Init starts the daemon with the desktop session, not with
systemd. QEMU's 440 Hz test should not take this path; it uses the ALSA
backend in (a) against the wav audiodev. So (c) is not a substitute for
(a). It is a second backend.

Latency: the host's running quantum is 1024 frames, 21.3 ms, before
device delay. A client can ask for less, down to min-quantum 32, up to
2048, unless we set `force-quantum`. End-to-end PipeWire latency was not
measured. Expect the quantum plus one device period, and expect Bluetooth
to be tens of milliseconds and to be a different clock. CPU: a wake-up
per quantum, same shape as our ring, plus the daemon's mix. Complexity:
a daemon, a session manager, and a second volume (Deskbar versus
PipeWire). Risk: the daemon dies and the presenter has to reconnect; the
quantum changes under us; the clock we publish has to follow
`spa_io_clock.position` of the driver, not the number of frames we wrote
into the stream.

CLAUDE.md: a daemon is new, and the guide's display path refuses extra
daemons (no udev, no libinput). Audio is not that paragraph. PipeWire is
the native Linux API for the thing we want, which is the opposite of
shoehorning. Running it is a product choice, not a shim.

### (d) Kanso nodes on the PipeWire graph

Literal reading: each Kanso node is a PipeWire node, and a roster
connection is a PipeWire link.

Two shapes, both looked at:

- In-process filter loaded into the pipewire daemon. The process callback
  may not block, allocate, or read a port. Kanso nodes do all three
  (`BMediaEventLooper` waits on its port; decoders do file I/O). A crashed
  add-on takes down every client's audio. media_addon_server exists so
  that does not happen. This shape is a no.
- One `pw_filter` client per node, woken every quantum. Feasible for the
  realtime tail (gain, mix, resample) and a bad fit for demux and decode,
  whose runtime is unbounded. PipeWire's own design keeps decoding outside
  the graph. Video cannot be a PipeWire sink without a second display
  path. app_server owns the glass. A PipeWire video sink would draw
  around it.

`BMediaRoster::Connect` does not map onto a PipeWire link except for raw
audio ports that exist on both sides. File readers, offline nodes,
`BBufferConsumer`s inside an app, and the video presenter have no
PipeWire port. Maintaining both graphs and trying to keep them equal is
two designs.

What a Kanso node would look like as a PipeWire node, if we forced it:
an in-process `pw_filter` only for code we trust and that finishes inside
a quantum; a client per node otherwise, with `spa` buffers instead of
`BBuffer`s. Node latency in Kanso is a microsecond field
(`SetEventLatency` plus scheduling latency). PipeWire latency is
`quantum * n + driver delay`. They are the same idea and not the same
number. Publishing PipeWire's `spa_io_clock` (`nsec`, `position`, `rate`,
`delay`, `rate_diff`) through `PublishTime` is straightforward.
Pretending every roster edge is a link is not.

CLAUDE.md: putting Kanso's model inside PipeWire's callback is
shoehorning in the other direction. Port the device edge to PipeWire.
Don't port the node model.

Recommendation: not literal (d).

### The leaning, taken apart

The leaning was: nodes on the PipeWire path (d); one hardware clock, the
audio crystal, for audio, video and the time sources; feed it through
PipeWire or straight to ALSA; break ffmpeg into demux, decode and
resample instead of G27's monolithic plugin.

The crystal clock and the split ffmpeg are right, and they come from the
AOS design, which is not a PipeWire graph. AOS presents to ALSA. PipeWire
is how a Linux DAW gets a port. Those are different decisions that the
leaning ties together.

"Through PipeWire or straight to ALSA" is one presenter interface and two
backends, selected per boot (or per mode), not two stacks at once. Only
one of them owns the device. Exclusive `hw:` and a PipeWire daemon that
also wants `hw:` is `EBUSY`. pipewire-alsa as the "ALSA" backend is
PipeWire with an extra disguise. The interface is: open, write a period,
read the hardware position, report rate and period. ALSA implements it
with `snd_pcm` and `snd_pcm_status`. PipeWire implements it with
`pw_stream` and `spa_io_clock.position` / `delay`. Upstream of that
interface, the rings and the `BTimeSource` do not change.

What that does to G27:

- Part A as written (port the 9000-line ffmpeg plugin, in-process
  `BMediaFile` / `BMediaTrack` tests) is not the playback path. The hold
  in `223646f` is correct.
- Playback becomes demux worker (libavformat) → packet ring → one codec
  worker (libavcodec, one decoder) → frame ring → resample node
  (libswresample, only if the device rate differs) → mixer ring →
  presenter. Workers are children of the decoder node, pidfd-watched,
  rings passed as memfds. One executable, codec name on argv, not ten
  copies of the same loop.
- `BMediaFile` / `BMediaTrack` stay in-process and can call the same
  libavcodec for MediaConverter, thumbnails and the part-A checksum
  tests. A file-to-file convert has no clock and no graph. Forcing it
  through a worker adds a failure domain and nothing else. The plugin
  ABI stays for `raw_decoder`, `au_reader`, and any non-ffmpeg add-on.
  `ape_reader` stays deferred, as G27 already says.
- Part B's MediaPlayer connects nodes. It does not pull frames on its
  own thread and sleep until the PTS. Sync is the presenter's comparison
  of `pts_ns` with the device clock. SoundRecorder reads the capture
  backend. Cortex shows the Kanso roster graph, not the PipeWire graph.
  MidiPlayer is unchanged at the audio edge: `BSoundPlayer` into the mixer.
- The image still needs libavcodec, libavformat, libswresample, and
  libswscale for video. The win is not size. The win is that a decoder
  crash does not kill the app or the mixer, and that resample is not
  hidden inside an MP3 worker hardcoded to 48000.

### Honest comparison with (a)

(a) is the smaller, stricter, lower-latency design.

- Image: about 1.4 MB of ALSA against about 13 MB of PipeWire plus a
  session manager, before JACK and Bluetooth.
- Latency floor: a period we choose (5.3 ms at 256) against a quantum
  this host currently runs at 21.3 ms, plus device delay we did not
  measure. We can ask PipeWire for a smaller quantum. We cannot make it
  equal to a bare `hw:` period, because the daemon has its own cycle.
- Clock: (a) reads the DMA pointer. A PipeWire backend reads PipeWire's
  idea of the driver position, which is the right clock only if that
  position is the driver and not the stream write counter. Both can feed
  the same `BTimeSource`. (a) has fewer places to get it wrong.
- Failure: (a) has one process we wrote. (c) has a daemon we didn't, and
  a reconnect path.
- QEMU: the phase-2 wav test is naturally (a). Adding PipeWire to that
  test adds a boot dependency for a 440 Hz tone.
- Linux apps: (a) locks them out. That is the whole cost, and it is the
  cost the leaning is trying to avoid. A DAW that speaks JACK, a browser,
  a Bluetooth headset, an NLE's monitor bus: all `EBUSY` or silent.
  Kanso's purpose includes those programs. app_server can own the glass
  because we do not promise Wayland at the same time. We would be
  promising PipeWire and then taking the device.

So (a) is what we should ship for the guest test and for a mode that
wants the device alone. It is a bad default for a desktop that is
supposed to run Linux audio apps. (d) as "every node is a PipeWire node"
does not survive the decoder, the video sink, or the realtime rules.
(c) as the desktop backend, (a) as the other backend, AOS rings in
front of both, is the combination that keeps the crystal clock and the
Linux port without two node graphs.

## 4. Time sources

These are not three interchangeable clocks. One of them is the transport.

### Memfd `TimeSourceTransmit`

This is how a clock is published. Clients call `PerformanceTimeFor` with
no syscall. The page already has the right layout, and it is already
`B_FULL_LOCK` at creation. On Kanso the client cannot `find_area` it.
The presenter (or media_server, once, at `MakeTimeSourceFor`) passes the
memfd, and the client `kanso_area_import`s it. `PublishTime` stays the
writer. One writer, many readers; the existing atomic indices are the
protocol.

Files: `TimeSource.cpp` (`FinishCreate`, the client constructor, and the
slave list which today stores a `port_id` and has to store a team), plus
the roster call that hands the fd over. A small change. Latency of a read
is a shared-memory load. Risk is a client that maps a dead presenter's
page; the pidfd teardown unmaps it and `GetTime` fails closed.

It does not answer "what time is it". It answers "how does a client see
the triple".

### Device position as the master

`performance_time` advances with frames the device has consumed:
`hw_ptr * 1000000 / rate` microseconds, which is Kanso's `bigtime_t`.
`real_time` is `CLOCK_MONOTONIC` at the moment of that reading, because
that is the clock `SnoozeUntil` and `system_time` already sleep on.
`drift` is the ratio of performance elapsed to real elapsed since the
previous publish, and `PublishTime` rejects a drift ≤ 0. Publish once per
period, from the presenter only.

`PerformanceTimeFor(real)` and `RealTimeFor(perf)` keep their current
extrapolation. Between publishes (one period, 5–21 ms) clients
extrapolate. That is what the 128-deep log is for. A discontinuity
(xrun, device switch, seek) is `BroadcastTimeWarp`, which Kanso already
sends to slaves. Slave ports need the team from question 1.

`CLOCK_MONOTONIC_RAW` is the AOS drift diagnostic and nothing else. Do
not publish it as `real_time` while sleeping on `CLOCK_MONOTONIC`: the
two diverge under NTP slew, and `SnoozeUntil` would aim at the wrong
instant. NTP slew of `CLOCK_MONOTONIC` is parts per million and shows up
as drift, which is the field's job.

Kanso's default system time source is the OS clock, not the DAC. This is
a deliberate change, and it is the right one for picture sync: video
waits on the clock of what the listener hears. When the backend is
PipeWire, the position is the driver clock PipeWire reports, including a
Bluetooth sink whose "crystal" is the headset. Video follows that. When
the sink changes, the presenter warps. Do not hardcode 48000 in the
clock. AOS does; we shouldn't.

Files: the presenter and `TimeSource::PublishTime`. The kit math stays.
Complexity is getting the pointer right (hardware pointer, not the write
counter). Risk is a bad delay reading that seeks the picture by one
period. That is testable with the phase-2 wav capture later; it is not
testable now.

### `CLOCK_MONOTONIC` plus drift correction, as the master

This is Kanso's system time source. Audio is then a slave and has to
resample, or it drifts and the picture (if locked to monotonic) leaves
the sound. The prototype's own jitter under the compile is several
milliseconds at p99 on `SCHED_OTHER`. A monotonic master does not remove
that; it makes video track the CPU clock while the DAC tracks its
crystal. They diverge.

Use monotonic as the real axis of the device clock. Do not use it as the
thing performance time counts.

Recommendation: memfd transmit of the device position, real axis
`CLOCK_MONOTONIC`, RAW only for the diagnostic print.

## 5. Realtime scheduling

The mapping already exists. `set_thread_priority` asks for `SCHED_FIFO`
at `sched_get_priority_min + (priority - 100)` when priority ≥ 100, and
clamps to `sched_get_priority_max`. `B_REAL_TIME_PRIORITY` (120) becomes
min+20, which is 21 on a normal Linux. `B_AUDIO_PLAYBACK` (115) becomes
min+15. `B_URGENT_PRIORITY` (110), the default for `BMediaEventLooper`
and `SoundPlayNode`, becomes min+10. Video's suggested priority (20)
does not enter FIFO. That split is worth keeping: the thread that feeds
the DAC is the realtime thread; a decoder is not.

`SCHED_RR` would time-slice realtime threads. Kanso's realtime threads
run until they block. FIFO matches. The code uses FIFO. Leave it.

On this host the call fails. `RLIMIT_RTPRIO` is 0, the comment in
`Thread.cpp` says `EPERM` is ignored, and a failed
`sched_setscheduler` does not fall through to `setpriority`. The thread
stays where it was. The loaded runs are what that means: inter-arrival
p99 of one whole period while eight compilers run. The quiet runs (max
wake-up 0.37 ms on eventfd) show the same thread is fine when the machine
is not saturated. FIFO is for the saturated case.

Who grants it. Not rtkit. rtkit is a D-Bus service with polkit, and we
have neither, and a daemon that hands FIFO to whoever asks is the wrong
shape. AOS Init is pid 1. It sets `RLIMIT_RTPRIO` and `RLIMIT_MEMLOCK`
on the desktop session and on the presenter before exec, then the rlimit
is inherited. Cap rtprio at 50. That covers every Kanso realtime level we
map (the highest, 120, maps to about 21) and refuses a thread that wants
99. Do not give `CAP_SYS_NICE` to apps.

`mlock`. `areas.cpp` locks only `B_FULL_LOCK`. The time-source page
already asks for that. `RealtimeAlloc` asks for `B_LAZY_LOCK`, so a node
heap can be paged. Change the presenter ring, the mix period, and the
time-source page to `B_FULL_LOCK`. Do not `mlock` decoder heaps; they are
large and they are not on the deadline. This host's memlock rlimit is
about 4 GB (`4103912` KB in the prototype log). A default guest limit is
often 64 KB, which fails `B_FULL_LOCK` for a multi-megabyte ring. Init
raises `RLIMIT_MEMLOCK` for the presenter. If `mlock` fails, `create_area`
already returns the error. Do not ignore it on the presenter.

A missed deadline. The node sees lateness and its run mode. The
presenter's rule, on top of that: `snd_pcm_writei` returning `-EPIPE`, or
a PipeWire xrun, prepares the device, drops to the next period, and
publishes a new triple (or `BroadcastTimeWarp`). It does not write extra
periods to catch up. Catch-up is how the picture runs ahead of the sound.
The video presenter drops a frame whose `pts` is more than one frame late
and does not accumulate them. `B_OFFLINE` nodes (file convert) drop to
`B_NORMAL_PRIORITY` as `BMediaEventLooper::SetRunMode` already does, and
they never take FIFO.

## 6. Process model

`media_addon_server` is merged into `media_server`. The cost of that
split, and why the presenter stays separate, is in "Decisions taken".

Two roles, plus workers:

| Process | Owns | Dies, and |
|---|---|---|
| `media_server` | Roster, node ids, buffer-id table, notifications, dormant flavor scan, the memfd for the time-source page's directory. No sample touching. Does not own the device. | AOS Init restarts it. Running nodes keep their rings. New connects fail until it is back. |
| `media_presenter` | The ALSA fd or the PipeWire stream. The only writer of `PublishTime`. The mixer's downstream. | Init restarts it. media_server warps the clock. A decoder crash does not kill it, and its crash does not kill the roster. |

Codec workers are not Init services. The decoder node `posix_spawn`s
them, passes the memfds, and holds a pidfd. The worker ABI is the rings,
not a Kanso port.

Dead clients. Don't wait for `B_SOME_APP_QUIT`. That message only arrives
for teams the registrar knows, and a node can be registered by a team
that is not a full application. Copy the registrar's `TeamWatch`: pidfd
in an epoll, readable means exited, then `CleanupTeam` (nodes, buffer
ids, rings, slave-list entries). Also watch the presenter. `SO_PEERCRED` on the control connection stays as it is, so one
user cannot write another user's port.

Where the mixer runs: in the presenter process, or in media_server if we
want the mix to survive a presenter restart. Prefer the presenter. The
mix is realtime and it is the thing the device thread needs without a
hop. A separate mixer process would add one more ring and one more
wake-up per period (~50 µs, question 2) for a boundary we don't need.
Add-on code does not link into this process.

## 7. Who else uses this

They do not share buffer areas. They do share the mixer, and MIDI shares
the control-port bug.

- `BSoundPlayer` (`SoundPlayer.cpp`, `SoundPlayNode.cpp`): an in-app
  `BBufferProducer`, connected with `BMediaRoster::Connect` to the system
  mixer or to a consumer the caller passed. Same ports, same buffers,
  same time source as any other node. It does not open ALSA. Question 2
  and question 3 apply unchanged. Default priority `B_URGENT_PRIORITY`.
- `BGameSound` / `BPushGameSound` (`GameSoundDevice.cpp`,
  `GameProducer.cpp`): `GetAudioMixer` and `Connect`. `BPushGameSound` is
  the streaming buffer (`StreamingSoundBuffer`); `BSimpleGameSound` is
  the one-shot copy. Same producer path. No private device, no private
  area protocol.
- `play_sound` (`PlaySound.cpp`): roster as well.
- `midi_server`: its own process, endpoints and a device watcher. No
  sample areas, no mixer. It stays a separate server. G27 owns bringing
  it up.
- midi2 events: `write_port(consumer->fPort)` with no team. Across
  processes that is `B_BAD_PORT_ID` today. Same fix as question 1, on
  `BMidiConsumer` (`fPort` plus a reserved word used as the team) and on
  the roster message `"midi:port"`. The event payload is a few dozen
  bytes at musical rates. A ring would be ceremony. `SendToPort(team,
  port)` is enough. This is G27's kit, not this lane's code, but the
  answer has to be the same or MIDI between two apps never plays.
- `BSoftSynth`: a `BSoundPlayer` aimed at the mixer, after the MIDI event
  has been rendered. Audio follows question 3. The synth does not need
  its own clock; it uses the time source of the mixer, which is the
  device clock.

So: one device path, one buffer answer, one `(team, port)` rule. MIDI
events are the control-port rule without the ring. No third audio stack.

## Recommended combination

1. Control: question 1 (a). `team_id` in the existing reserved word.
   `kanso::ipc::SendToPort`. Roster RPCs still go to media_server. Peer
   control does not.
2. Bytes: question 2 (b), eventfd, one memfd ring per connection.
   Atomics with release/acquire. Video frames by reference, not inline.
   The AOS poll and the `/dev/shm` names do not come along.
3. Device: question 3 (c) as the desktop backend, question 3 (a) as the
   other backend of the same presenter. Not (b). Not literal (d).
   PipeWire's quantum on this host is 21.3 ms today; the ring wake-up is
   ~50 µs. The quantum is the cost of coexistence.
4. Clock: the device position (ALSA hardware pointer, or PipeWire's
   driver position), published through `TimeSourceTransmit` on a memfd.
   Real axis `CLOCK_MONOTONIC`. RAW for a diagnostic only.
5. Codecs: workers for playback. Resample runs inside the playback
   decoder and writes the device rate. `BMediaFile` / `BMediaTrack`
   stay in-process and return the file's format unless the caller asks
   for another. G27 part A is rewritten around that. The monolithic
   ffmpeg plugin is not ported as the playback graph.
6. Processes: merge `media_addon_server` into `media_server`. Presenter
   stays its own process and owns the device and the clock. pidfd
   teardown, same idea as `TeamWatch`.
7. Realtime: `SCHED_FIFO` only for the presenter and for a node that
   sets a realtime priority. Ordinary video playback stays
   `SCHED_OTHER` at about a 10 ms period. `mlock` the presenter ring
   and the time-source page only. A miss drops; it does not catch up.
8. `BSoundPlayer`, the game kit and the soft synth go through the mixer.
   midi2 events get `(team, port)` and no ring.

## Decisions

These were the open questions. The choices are in the next section.

1. Literal PipeWire graph, or PipeWire only as the device backend? A full
   graph gives DAWs a port on every node and cannot run a decoder or
   app_server video inside a quantum.
2. Desktop default: PipeWire, or exclusive ALSA? Coexistence and
   Bluetooth, against a 5.3 ms period we control and about 13 MB less
   image.
3. G27 playback: workers, or the monolithic ffmpeg plugin? Isolation and
   a real graph, against a straight port of Kanso's add-on and in-process
   tests that already match upstream.
4. `BMediaTrack`: in-process libavcodec, or a worker for every decode?
   MediaConverter stays a function call, against a single code path.
5. Resample inside the decoder, as AOS does, or its own node? Fewer
   processes, against a clock that is not hardcoded to 48000.
6. `RLIMIT_RTPRIO` for the whole session, or only the presenter? App
   nodes such as `BSoundPlayer` can meet a deadline, against a smaller
   set of threads that are allowed to freeze the machine.
7. Keep `media_addon_server`, or merge it into `media_server`? A bad
   add-on does not kill the roster, against one less process.

## Decisions taken

Picked 2026-12-08.

1. **PipeWire is the device backend.** A Kanso node is not a PipeWire
   node. The presenter is one playback stream. Capture is not one
   stream: a granted listener names one PCM from the capture list, and
   the presenter opens that PCM only while the listener holds it. A
   second listener can name a different PCM. Two capture streams can
   be open. Choosing a mic per call is that name, not a second mixer.
2. **The desktop default is PipeWire.** Exclusive ALSA stays the other
   backend of the same presenter, for the QEMU wav test and for a mode
   that wants the device alone. They do not run at once.
3. **Playback is workers.** The monolithic ffmpeg plugin is not the
   playback path. It is large, it runs in the app, and a bug in it is
   hard to separate from the mixer. Demux, one codec worker, and the
   mixer's ring stay the graph.
4. **`BMediaTrack` stays the Kanso API.** Upstream, `BMediaFile` /
   `BMediaTrack` load a `Decoder` add-on in the caller's team and
   `Decode()` runs on the caller's thread. A file convert has no clock
   and no graph. The playback worker and `BMediaTrack` call the same
   libavcodec. Only the worker is a process. MediaConverter, thumbnails,
   and the checksum tests stay function calls.
5. **Resample is inside the playback decoder.** The worker writes the
   device rate, the way AOS resamples inside the codec worker. The
   device rate is an input to that worker. A rate change (a new
   headset, a new quantum) restarts it with the new rate. `BMediaTrack`
   does not resample unless the caller sets an output format. The file's
   native format is what Kanso returns.
6. **Realtime is opt-in.** `Thread.cpp` already maps priority `>= 100`
   to `SCHED_FIFO` and leaves `B_VIDEO_PLAYBACK` (20) on `SCHED_OTHER`.
   Keep that. The presenter device thread is realtime because it owns
   the quantum. A node that asks (a phone call, a DAW, a live stream)
   gets `SCHED_FIFO` in its own team, and that team is the one whose
   `RLIMIT_RTPRIO` is raised. Ordinary video playback does not. Its
   target period is about 10 ms (512 frames at 48 kHz), which is enough
   for lip sync and is not a claim that the thread may freeze the
   machine. The session does not get the rlimit at boot. No rtkit.
7. **Merge `media_addon_server` into `media_server`.** Do not merge the
   presenter.

### Add-on server, cost and benefit

Upstream `src/servers/media_addon` is 1193 lines: `MediaAddonServer.cpp`
835, `MediaFilePlayer` 221, `SystemTimeSource` 137. `media_server` is
5083 lines and already launches, quits, and restarts the add-on server.

Merging does not delete the 835 lines. Flavor scan, autostart, and
global-node instantiate still run. They become objects in
`media_server`. `MediaFilePlayer` still plays system sounds.
`SystemTimeSource` stops being the master clock, because the presenter
publishes the device position. What actually goes away is the second
signature, the second port, the launch/quit/wait loop, the kit's second
messenger (`find_media_addon_server_port`, the add-on send path in
`DataExchange.cpp`), the "add-on server crashed" recovery in
`MediaDefs.cpp`, and one Init service. That is a few hundred lines of
plumbing and one process, not the 1193.

The split exists so `dlopen` of an add-on cannot kill the roster. Under
the choices above, that `dlopen` is no longer where the risky code
lives. Playback ffmpeg is a pidfd-watched worker. The device and the
clock are the presenter. `BMediaTrack` loads libavcodec in the app, so a
bad file kills the converter, not the roster. The add-on server's
remaining `dlopen` is the dormant flavor scan. We have no third-party
media add-ons yet. Porting the second server means porting the crash
boundary before we have the code it protects.

If the merged scan crashes, Init restarts `media_server`. Nodes that
already hold rings keep them. New connects fail until the roster is
back. That is the same failure the design already accepts for a
`media_server` crash. When a third-party add-on shows up, a
pidfd-watched scanner can come back without carrying Kanso's second
port protocol until then.

## Policy choice (AUD-001)

Kanso's own policy, `kanso-audio-policy`, not WirePlumber.

The product rule is jack sense and ELD: a live analog output, else USB
audio, else an HDMI or DisplayPort jack whose display takes audio, else
the built-in analog card. WirePlumber's default policy does not read
those HDA controls. It also pulls glib and Lua, and this image has no
logind, no system D-Bus, and no rtkit. PipeWire 0.3.81 is configured
with `-Dsession-managers=[]`, so a stream's autoconnect flag has nobody
to ask. The policy puts every playback and capture PCM in the graph
as its own node. The PipeWire name and the capture-list id come from
one function of the same card number, device number, card id, and USB
bus path. Today they do not. `node_name()` in `AudioGraph.cpp` builds
`kanso-play-<card>-<device>` and `kanso-cap-<card>-<device>`.
`CaptureList.cpp` builds `alsa-<card id>-<pcm>`, or the USB bus path
when the card is USB. When microphone `OPEN` is built, it finds the
PipeWire node by the `kanso-cap-<card>-<device>` string that function
returns for the `DEV` id. It does not parse the display name, and it
does not open whichever node PipeWire would pick for a stream called
`kanso-capture`.

Each of those nodes has `node.suspend-on-idle`, so an idle card can
be opened by a DAW.
The routing rule only chooses the default. `default.audio.sink` names
that node. The system mix (`kanso-playback`) and a PipeWire ALSA client
that is unlinked, or still linked to the previous default, follow it.
A stream linked to some other node is left there. Restarting PipeWire
drops those links, so the policy restarts it only when the set of
devices changes, not when the default moves. `/var/kanso/audio/sink`
is the exclusive-ALSA fallback path, not the only device.

Each listed output has a level in `/var/kanso/audio/volumes`. The Media
window and the Deskbar volume window show a slider for each one, beside
the system Master. The card's Master control stays at least as high as
the loudest output on that card. Channel counts above two are named on
the output (`(N ports)`) and listed as `port` lines the catalog reader
ignores. The image does not install WirePlumber. PipeWire 0.3.81 makes libudev
required whenever spa-alsa is on, and this image has no udev. A patch
drops that requirement and leaves out the udev card factory. The static
node list loads `api.alsa.pcm.sink`, which does not use it.

Host package sizes are not a Kanso measurement. The guest measurement
of the installed PipeWire tree and of idle CPU is recorded with the
QEMU run. Until that run, the numbers are not taken.

