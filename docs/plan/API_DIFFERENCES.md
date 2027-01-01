# API differences

Public Kanso APIs that Kanso implements differently. Apps ported from Kanso
read this file. Other lanes append their own sections.

## Media transport

`media_node`, `media_source`, and `media_destination` store the owning
`team_id` in the first reserved word (`Team()` / `SetTeam()`). Kanso ports
were process-global, so that word was unused. `0` means that no team was
stored, and `Team()` returns it as it is. `SendToPort` then uses a port of
this team.
`BMediaNode::Node()` and a node's own source or destination set it.

`BPrivate::media::dataexchange::SendToPort(team, port, ...)` and the
matching `QueryPort` send across processes with `kanso::ipc::SendToPort`.
A team of `0` or this team still uses `write_port`. The reply port of a
query stays in the caller.

Sample bytes for a connection are one memfd ring of fixed slots plus one
eventfd. The producer returns `B_WOULD_BLOCK` when the ring is full. The
consumer returns `B_CANCELED` when the peer's pidfd reports the process
has exited. `SendBuffer` still posts the Kanso buffer-id command. The
samples are not in that message.

`mix_period` sums those slots into one int16 period. Gain is a Q16
fraction, 65536 meaning unity, and the sum saturates. A ring with no
slot this period contributes silence.

`wav_create` / `wav_write` / `wav_close` store that period as 16-bit PCM.
The header is the 44-byte file QEMU's wav audiodev writes. `wav_read`
reads that header back.

`alsa_open` / `alsa_write` / `alsa_position` play that period on an ALSA
`hw` device and report how many frames the device has consumed. The
device rate and period are the ones `alsa_open` stored. `media_tone`
publishes a 440 Hz tone into the ring, mixes one period, and writes it.

`clock_create` / `clock_publish` / `clock_read` publish those consumed
frames as performance time, in microseconds at the device rate, on one
`TimeSourceTransmit` page. Real time is `CLOCK_MONOTONIC`. A position or
a real time that did not move returns `B_BAD_VALUE` and leaves the page
unchanged. `BTimeSource::GetTime` and `PublishTime` use that same page.
The device thread asks for `SCHED_FIFO` and stays on `SCHED_OTHER` when
the kernel refuses it.

`media_codec` is the playback decoder worker, one process. It reads a
file with libavformat, decodes one audio stream with libavcodec,
resamples to the device rate in that process, and publishes int16
periods on the connection ring. It does not open a device and it does
not ask for `SCHED_FIFO`. `BMediaTrack` is unchanged.

## Network (libnetapi)

### Link-level addresses

Kanso's link family is `AF_LINK` / `sockaddr_dl` / `IFT_*`. Kanso does not
define those. `BNetworkAddress` stores a link address as `sockaddr_ll`
(`AF_PACKET`).
`Family()` of a link address is `AF_PACKET`. `LinkLevelType()` returns
`uint16` and the value is an `ARPHRD_*` hardware type (`ARPHRD_ETHER`,
`ARPHRD_LOOPBACK` is 772 and does not fit in the old `uint8`).

`SetLinkLevelIndex` is `sll_ifindex`. `LinkLevelInterface` is
`if_indextoname`. `LinkLevelFrameType` is `sll_protocol` in host order.
`LinkLevelAddress` / `LinkLevelAddressLength` are `sll_addr` / `sll_halen`.
`sll_addr` is 8 bytes, so a longer hardware address is truncated.

Flatten writes `Length()` bytes of the native sockaddr. Unflatten accepts
`AF_INET`, `AF_INET6`, `AF_UNSPEC`, and `AF_PACKET` when the buffer is a
`sockaddr_ll`. `SetTo(AF_PACKET, host, ...)` parses colon-separated hex
and keeps the original string as the host name.

### Link settings

`Media()` / `SetMedia(int32)` and the `IFM_*` media words are removed.
The accessors are `LinkSpeed` (Mbit/s, or -1 when ethtool has no speed),
`IsFullDuplex`, `AutoNegotiation`, and
`SetLinkSettings(int32 speedMbit, bool fullDuplex, bool autoneg)`.
ethtool `ETHTOOL_GLINKSETTINGS` / `ETHTOOL_SLINKSETTINGS` backs them.
A device with no ethtool support returns `B_NOT_SUPPORTED` from the setter.

`HasLink()` is `IFF_LOWER_UP` (bit 16 of `ifi_flags`). glibc's
`ifr_flags` is a `short` and would drop that bit, so flags come from
rtnetlink.

### Routes

Flags on `BNetworkRoute` are Linux `rtm_flags` from `<net/route.h>`.
A default route is a destination whose prefix length is 0.
`AddRoute` sends the kernel `rtm_flags` 0, protocol `RTPROT_STATIC`,
table `RT_TABLE_MAIN`, and `NLM_F_CREATE|NLM_F_EXCL`. `BNetworkRoute`
has no metric. `AddRoute` sends `RTA_PRIORITY` 750 for a default route
over Bluetooth (`bnep*`), so that it stays behind the others, and no
priority for any other route. The route's MTU, when set, is nested
`RTA_METRICS` / `RTAX_MTU`.

`GetRoutes` with a non-zero filter keeps routes where
`(rtm_flags & filterFlags) != 0`. An unknown family is `B_BAD_VALUE`.
A sockaddr family the helper cannot size is `B_UNSUPPORTED`.

### Interfaces

`BNetworkRoster::AddInterface` sets `IFF_UP` on an existing link.
`RemoveInterface` clears `IFF_UP`. Neither creates nor deletes a
netdevice. A name the kernel does not have is `B_NAME_NOT_FOUND`.

`BNetworkInterface::SetMetric` returns `B_NOT_SUPPORTED`. `Metric()`
returns 0. Address flags copied from the kernel are Linux `IFA_F_*`.
`GetStats` prefers `IFLA_STATS64` and otherwise widens `IFLA_STATS`
field by field. A reply that has neither attribute returns
`B_NOT_SUPPORTED`. Packet counters saturate to `uint32`. Linux does
not count transmitted multicast, so `send.multicast_packets` is
`kIfreqStatsUnavailable` (`0xffffffff`). That constant overlaps a
saturated counter. It is the documented unavailable value.
`Type()` is `ifi_type` (`ARPHRD_*`).

`IsAutoConfigure` does not test interface flags. Linux has no
auto-config flag in `ifi_flags`. An address with no configured value
falls through to the persistent `auto_config` setting.

### Wireless

`IsWireless` is true when `/sys/class/net/<if>/wireless` or `phy80211`
exists. Tests may also point `KANSO_WPA_CTRL_DIR` at a directory of
control sockets; a socket whose name matches the interface counts only
when that variable is set. The production path is
`/var/run/wpa_supplicant/<ifname>`.

Wireless methods on a non-wireless name return `B_NOT_SUPPORTED`.
A missing control socket returns `B_ENTRY_NOT_FOUND`. `SCAN` that
answers `FAIL-BUSY` is treated as a scan already running.
`Control(int, void*)` returns `B_NOT_SUPPORTED`.

### Notifications

`start_watching_network` subscribes to rtnetlink groups for links,
IPv4 and IPv6 addresses, and IPv4 and IPv6 routes. Address and route
events use opcode `B_NETWORK_INTERFACE_CHANGED` and a string field
`event` of `address-added`, `address-removed`, `route-added`, or
`route-removed`. A change of `IFF_LOWER_UP` uses
`B_NETWORK_DEVICE_LINK_CHANGED` and adds `link speed` when ethtool
knows it.

The watcher stores the `BMessenger` so start and stop still match.
Delivery is `BMessenger::SendMessage` to each watcher whose flags ask for
the event, plus net_server's in-process `kanso::NetworkEventSink`.

### TLS

`BSecureSocket` and `BCertificate` use the OpenSSL 3 API
(`OPENSSL_API_COMPAT=30000`, `OPENSSL_NO_DEPRECATED`): `TLS_method`,
`SSL_CTX_set_default_verify_paths`, `ASN1_TIME_to_tm`,
`X509_get0_notBefore` / `X509_get0_notAfter`. CMake
`find_package(OpenSSL 3 REQUIRED)` builds these sources. The OpenSSL
bodies are unconditional.

### net_server

`net_server` is a native service on libnetapi, with its own socket
thread. Kit calls try `BMessenger(kNetServerSignature)` when
`be_roster` is set, and otherwise a `SOCK_SEQPACKET` abstract socket
`\0kanso/<uid>/service/net_server`. Message what-codes and fields are
the public `NetServer.h` set.

Settings live under `KANSO_SETTINGS_DIRECTORY` when that variable is
set, otherwise `find_directory(B_SYSTEM_SETTINGS_DIRECTORY)` plus
`network/`. Resolver output is that directory's `resolv.conf`.

An interface with no settings and no IPv4 starts the Kanso DHCP
client. The client configures the address through `BNetworkInterface`.
Discover and request are sent as IP source `0.0.0.0` on an
`AF_PACKET` socket. A UDP `sendmsg` from an address-less interface is
rewritten with some other local address, and servers ignore it. The
UDP socket still uses `SO_REUSEADDR`, `SO_BROADCAST`,
`SO_BINDTODEVICE` (the interface name), and `IP_PKTINFO`, and the
DHCP broadcast flag is set. IPv6 autoconfiguration is the kernel's
`accept_ra`. Static IPv6 is `AddAddress`.

`Run()` configures interfaces when `KANSO_NET_SERVER_CONFIGURE=1`,
or when this process's network namespace differs from pid 1.
`StartService()` only publishes the socket. The AOS Init service
table seeds `net_server` at `/usr/bin/net_server` with
`KANSO_NET_SERVER_CONFIGURE=1`. `kMsgIsServiceRunning` replies `B_NOT_SUPPORTED`
without a `running` field. The PPP server and the built-in telnet/ftp
service are deleted.

## CPU info (`get_cpu_info`)

`active_time` is microseconds of non-idle time. One `pread` pass over
`/proc/stat` supplies every `cpuN` line: user + nice + system + irq +
softirq + steal. Idle and iowait are not added. Guest time is already
inside user, so it is not added again. Ticks convert with
`sysconf(_SC_CLK_TCK)`.

`current_frequency` is hertz. `/sys/devices/system/cpu/cpuN/cpufreq/scaling_cur_freq`
is kilohertz and is multiplied by 1000. If that file is absent (common
on QEMU with no cpufreq driver), the frequency is 0. Kanso does not
invent a clock.

`enabled` is `cpuN/online`. A missing `online` file means the CPU is
online; `cpu0` has no such file. An offline CPU still occupies its slot.

`firstCPU + cpuCount` above `get_system_info`'s `cpu_count`
(`sysconf(_SC_NPROCESSORS_ONLN)`) is `B_BAD_VALUE`. A null `info`
pointer is `B_BAD_VALUE`. `cpuCount == 0` is `B_OK` and writes nothing.

## Resources in ELF files

Kanso appends a resource container after the last ELF segment. Kanso
does not. `strip` rewrites the file and drops those trailing bytes, and
buildroot strips every target binary. Resources live in a non-allocated,
read-only section named `.kanso.rsrc`, added after the link with
`objcopy --add-section` with section flags `readonly,noload`.
`strip --strip-unneeded` keeps that section. The section holds the x86 resource file
`kanso-rc` writes (`RS\0\0` plus the container). `ResourceFile` finds
the section through the section headers and reads the container from
that range. A leading `RS\0\0` is skipped. A section that does not start
with that magic is the container itself. There is no appended-data path
for ELF.

An ELF with no `.kanso.rsrc` section, or a section of size 0, has no
resources and returns `B_OK`. `SHN_XINDEX` is honored. An index that
cannot be resolved is treated as no section.

`WriteResources` on an ELF returns `B_NOT_SUPPORTED`. `SetTo` with
`clobber` true on an ELF also returns `B_NOT_SUPPORTED`, because that
path would otherwise ignore the write status. Plain resource files
(`.rsrc`, and the attribute-only case) are unchanged.

`BApplication::AppResources()`, `BResources` on an image file, and
`BTranslationUtils` / `BIconUtils` use that reader as before.

`kanso-rc` defines `KANSO_TARGET_PLATFORM_KANSO`, so `registrar.rdef`
keeps its vector icon. `KANSO_OFFICIAL_RELEASE` is not defined, so
`TrackerIcons.rdef` uses the development boot-volume icon. Both
branches define `R_BootVolumeIcon`.

These upstream resource files are not attached, because Kanso does not
build the library or application they belong to: `libmedia.rdef`,
`libtextencoding.rdef` (text encoding is folded into `libtranslation`;
that kit does not open its own resources), `libmail.rdef`, the package
kit rdefs, preference rdefs, and `DeskbarViewIcons.rdef`.

## Deskbar menu_entries

A `directory` value in `menu_entries` may be a `find_directory` constant
name (`B_USER_DESKBAR_DIRECTORY`) or that name plus a relative suffix
(`B_USER_DATA_DIRECTORY/deskbar/menu`). `VirtualDirectoryManager` resolves
it for the user who reads the file. An absolute path is unchanged. A
token that does not resolve is skipped, so one bad line does not drop
the rest of the menu. There is one code path. Kanso does not write a
per-user copy of the file at login.

## Roster launch

A Kanso port stays in the process that created it. `set_port_owner` of
another team returns `B_NOT_SUPPORTED`. `BRoster::Launch` therefore does
not install a registrar-created looper port. The new app keeps the port
`BLooper` created and passes it to `CompleteRegistration`.

Messages for an app that has no port yet are given to the registrar
(`B_REG_QUEUE_LAUNCH_MESSAGES`). It delivers them when the port arrives.
An app that exits before then is removed by the registrar's pidfd watch,
and a later launch of that signature is not `B_ALREADY_RUNNING`.

A flattened `entry_ref` (`BMessage::AddRef`, `BPath::Flatten`) carries the
sender's path for the ref's directory after the name. Linux can't turn an
inode into a path, so a process otherwise resolves only directories it has
opened (`path_cache.cpp`). The receiver keeps the path only when `lstat`
shows the ref's device and directory inode. A ref with no path, or with a
stale one, resolves only if the receiver has seen that directory itself.
Deskbar's recent menus use that path: `TDeskbarMenu::DefaultTarget` is
Tracker when Tracker is running, and `BarApp` only when it is not.

## Deskbar location

`BDeskbar::SetLocation` sends `location` and `expand`. It does not send
`mini`. `TBarWindow::SetLocation` treats a missing `mini` as not mini.
The preferences corner selector still sends `mini` when that mode is on.

## load_image children

`load_image()` forks a child that waits for `resume_thread()`. Linux keeps an
exited child as a zombie until its parent waits for it; Kanso drops a team
nobody waits for. Tracker and Deskbar launch apps and never wait, so after
resume libkanso watches the child's pidfd on one "image reaper" thread per
process and collects it when it exits. `wait_for_thread()` and
`kill_thread()` collect through the same code, so a child is reaped once.
The exit status of the last 256 collected images is kept, so a
`wait_for_thread()` after the exit still returns it, once. Their pipes and
pidfd are closed at collection.

## App modules and load_add_on

Every program `kanso_port_program` builds is a shared module plus a thin
executable.

The module is `<name>.so` (that SONAME) at `/usr/lib/kanso/apps/<name>.so`.
The executable is `/usr/bin/<name>`. Its `DT_NEEDED` is that SONAME. Its
`RUNPATH` is `$ORIGIN/../lib/kanso/apps`, which is `/usr/lib/kanso/apps`
for `/usr/bin/<name>` and the same relative directory in the build tree.
Resources (`.kanso.rsrc`: signature, icons, app flags) stay on the
executable. `BAppFileInfo`, Tracker, and Deskbar read that file.

`load_add_on` of a position-independent executable (ELF `ET_DYN` with
`DF_1_PIE`) does not dlopen that file. glibc refuses
("cannot dynamically load position-independent executable"). It reads
`DT_NEEDED` and `DT_RUNPATH` (`DT_RPATH` only when `DT_RUNPATH` is
absent), expands `$ORIGIN` and `${ORIGIN}` against the executable's
directory, and dlopens the one resolved regular file whose directory
path ends in `lib/kanso/apps`. The image's public name stays the path
the caller passed, so `get_image_info`, `our_image`, and `SetToImage`
see the executable. Symbol bytes are read from the mapped module.

A PIE with no such file, or with more than one, returns
`B_NOT_AN_EXECUTABLE`. `load_add_on` writes that to stderr and to
syslog. Walking the team's images does not: Deskbar, Tracker, and the
servers are PIEs and have no app module. A file that is not a PIE is
dlopened as itself.

The module is linked `-Bsymbolic-functions`, so a function it defines
binds to itself when the loading executable exports the same name
(Deskbar's `Switcher` and the Switcher app). Typeinfo stays
interposable, so `dynamic_cast` of a replicant to `BView` still uses
libbe's type.

When the app itself is running, the mapped module's public name is the
thin executable. Code that finds "the image containing this function"
then opens the executable's resources.

## Translators

Each translator is a loadable add-on under
`/usr/lib/kanso/add-ons/Translators/<Name>` with no `.so` suffix. The
names are the upstream package names (`STXTTranslator`, `PNGTranslator`,
and the rest). `find_directory(B_SYSTEM_ADDONS_DIRECTORY)` is
`/usr/lib/kanso/add-ons`. `BTranslatorRoster` appends `Translators`, the
same lookup Kanso does under `/system/add-ons/Translators`.

`Identify`, `Translate`, and `make_nth_translator` behave as they do on
Kanso. A tier-2 translator whose library pkg-config cannot find is left
out of the build. Nothing is installed in its place.

Image init and term hooks (`initialize_before`, `initialize_after`,
`terminate_before`, `terminate_after`) run only when that image defines
them. An add-on that links `libbe` does not run libbe's hooks. Libbe's
own hooks still run when libbe is loaded and unloaded.

Not built: AVIF (`libavif`), JPEG 2000 (`jasper`), RAW (`libraw`),
ICNS (`libicns`, `jasper`, `libpng`), WonderBrush (`zlib`). The JPEG
translator still compiles the raw translator's `TIFF.h` and
`ReadHelper.h`, which it uses to read EXIF. The RAW translator itself
is not built.

`BBitmap` and `BBitmapStream` keep a server-backed bitmap when `be_app`
is set, so `DrawBitmap` still has a server token. When `be_app` is
null, both force `B_BITMAP_NO_SERVER_LINK` and the pixels live in a
local buffer. A process with no application does not open an
app_server link. Translators that allocate a `BBitmap` directly, such
as GIF, take the same path.

`GIFSave` acquires the translator's `TranslatorSettings` and releases
that reference in its destructor. The upstream destructor released a
reference it had not acquired, which freed the settings the translator
still used.

WebP `Identify` accepts a file shorter than 256 bytes when
`WebPGetInfo` accepts the bytes that are there. The upstream read
asked for 256 bytes and rejected a short file. The PCX translator
still has its PCX output format commented out, so it only decodes.

A one-color image used to leave `SavePalette`'s bit count at 0. GIF
writes that count minus one into the header, so the file claimed a
256-color table and then stored three palette bytes. The palette is
now at least two entries, which is the smallest table GIF89a can
store, and the LZW code size is at least 2. WebP still encodes with
the upstream default quality of 60, so a solid color can come back a
few levels away from the source.

## Apps (APPS2)

PrintScreen with no modifiers is handled in `BWindow`
(`kits/interface/Window.cpp`), not in input_server, app_server, or
Shortcuts. It launches `application/x-vnd.kanso-screenshot-cli`, which
is `/usr/bin/screenshot`. Option launches the same CLI with `--area`.
Control adds `--clipboard` and Shift adds `--silent`; those launch the
GUI signature `application/x-vnd.kanso-screenshot`. The CLI then starts
the GUI with `posix_spawn` and `--kanso-capture <file>`. Roster
`Launch` does not wait for the port of a new team: the registrar keeps
the launch messages (`B_REG_QUEUE_LAUNCH_MESSAGES`), replies at once, and
delivers them when the app registers. It drops them when the app ends
before that.

Devices reads `/sys/bus/pci/devices`, `/sys/bus/usb/devices`, ACPI, and
platform. Names come from `pci.ids` / `usb.ids` when those files exist
(`/usr/share/hwdata`, `/usr/share/misc`, or `/usr/share`). A missing id
is printed in hex. A missing driver is "unknown". The block-driver
control stays disabled and returns no success: Linux drivers are not
unbound from this panel. There is no Kanso device manager.

`BVolume::KnowsQuery()` is true on volumes with user xattrs and on the
document volume. MusicCollection uses only `BQuery` there. On other
persistent volumes that know attributes it walks the volume and lists
files whose `BEOS:TYPE` attribute begins with `audio/`. That walk does
not emit live node-monitor updates.

VirtualMemory lists `/proc/swaps` and does not change swap. Creating or
removing swap needs `swapon`, `swapoff`, and `mkswap` through a
privileged helper of the kind Time uses. That helper is not installed.
The change path returns `B_NOT_ALLOWED` and writes nothing.

PoorMan's default web folder is `find_directory(B_USER_DIRECTORY)` plus
`public_html` (or `/var/public_html` when the home directory cannot be
found). The directory is created when it is missing, then the server
starts. The IPv6 listen address uses `sockaddr_in6` / `in6addr_any`.

ScreenSaver and screen_blanker are not ported. app_server can answer
`AS_IDLE_TIME` (`EventDispatcher::IdleTime()`), which is a passive
query, not a hook that launches a saver. `LinuxFBHWInterface::SetDPMSMode`
returns `B_NOT_SUPPORTED` and does not call `FBIOBLANK`. input_server
has no screen_saver filter. Owner: GFX.
## Command-line tools (BIN)

`fs_create_index`, `fs_remove_index`, and `fs_stat_index` return
`B_UNSUPPORTED` and set `errno` to that status. `L5_FsTest` expects
the status itself, not `-1`. There is no on-disk index. `_kern_open_query`
walks the volume and compares typed xattrs (`user.kanso.*`, the same
bytes `fs_write_attr` stores). `B_FS_HAS_QUERY` is set on filesystems
that have user xattrs, so `BVolume::KnowsQuery` is true there. A live
query does not push updates. `query` lists matches by scanning.
`mkindex` prints `strerror` of the create-index error and still returns
0, which is the upstream exit. `lsindex` and `rmindex` return non-zero.
`reindex` rewrites the named attribute; creating the index fails and
that failure is ignored by the tool. A B+tree index is still FS-007.
The roster's `query_for_app` skips a volume when `fs_stat_index` of
`BEOS:APP_SIG` fails, so launching an app does not scan the disk.

`findpaths -r`, and `findpaths -d` on a path, return `B_NOT_SUPPORTED`.
The package kit (`BPackageResolvableExpression`,
`BFatalErrorException`) is not ported. `find_path_for_path_etc` already
returns `B_NOT_SUPPORTED` when a dependency is set.

`urlwrapper` nfs URLs used `fs_mount_volume`. That call is not ported.
The tool prints `B_NOT_SUPPORTED` and does not create a directory.

`isvolume -readonly-partion` (the upstream spelling) used
`BDiskDeviceRoster`. The disk device kit is not in this tree. The
option prints `B_NOT_SUPPORTED`. The filesystem flag checks use
`fs_stat_dev`.

`shutdown -q` used `_kern_shutdown`. Kanso has no such syscall. `-q`
prints `B_NOT_SUPPORTED` and returns 2. A shutdown without `-q` is
`BRoster::Private::ShutDown`, the same call Deskbar's menu uses.

`is_computer_on` returns 1. Kanso's `_user_is_computer_on` does the
same. `sysinfo` uses it as a gate and otherwise prints `get_system_info`.

`hey` constructs `BServer` with `initGUI` false. It only sends
scripting messages. `BApplication`'s constructor exits when app_server
is absent, which a command-line tool must not do. The server still
registers with the registrar.

Attribute tools open the file with `_kern_open`. `fs_read_attr` looks
the descriptor up in Kanso's table, and a glibc `open` fd is not in
that table. There is no `fs_fopen_attr`: an attribute is an xattr, not
a file descriptor. `mvattr` copies with `fs_read_attr` and
`fs_write_attr`. `fs_write_attr` at offset 0 does not shorten a longer
attribute, so a forced replace removes the destination attribute first
when the name changes. `rmattr -p` matches with `fnmatch` and
`fs_read_attr_dir`. The `DIR*` from `fs_open_attr_dir` is not a glibc
`DIR`; `flat/dirent.h` uses Kanso's `d_name` offset, which breaks
`glob` `GLOB_ALTDIRFUNC`.

`argv_save` is the same pointer as `__libc_argv`, captured from the
`.init_array` argument. `spybmessage` prints it before calling an
add-on's `main`. `trash` walks volumes with `next_dev(int32*)`. Kanso's
`dev_t` is the Linux device number, so the cookie is not the device.

`open` of a document whose preferred application is a signature uses
`BRoster::_TranslateType` (`Roster.cpp` around the `GetAppHint` check).
That resolves the signature from the MIME database app hint.
`create_app_meta_mime` installs the hint only when the executable has a
`BEOS:APP_SIG` attribute (`AppMetaMimeCreator.cpp` reads that
attribute, not the resource). With no hint, the roster queries.
`query_for_app` skips any volume whose `BEOS:APP_SIG` index is missing,
and Kanso does not create indexes, so the call still returns
`B_LAUNCH_FAILED_APP_NOT_FOUND` without a scan. A running app reached as
`open <signature> <file>` is `GetAppList` plus `B_REFS_RECEIVED` and
does not need a query. Loading an application replicant through
`desklink` waits on APP-033.

## Media formats (MEDIA-020)

`media_format.encoding` for an encoded audio or video stream is the
FFmpeg `AVCodecID`. Zero stays the kit wildcard, so a registered decoder
publishes that id and leaves rate, channel count and size at zero. The
reader publishes the same id plus the stream's native rate, channels
and size. `user_data_type` `'AvFf'` carries the `AVSampleFormat` or
`AVPixelFormat` as a 32-bit integer in `user_data`. `Matches()` does
not compare `user_data`.

Add-on code does not call `media_format` or `media_encode_info`
constructors. Those symbols live in the media kit archive. A plugin
fills a byte buffer, or writes fields on an object the kit already
cleared.

Decoded audio stays packed in the file's sample format unless the
caller sets a different rate, channel count or sample format. That
request is the only path that loads `libkanso_resample.so`. Decoded
video stays tightly packed I420 (`B_YUV420`) unless the caller sets
another colorspace or the frame is not 4:2:0. That request loads
`libkanso_scale.so` and writes `B_RGB32` (`B,G,R,x`).

Plugin bases (`ReaderPlugin`, `DecoderPlugin`, `WriterPlugin`,
`EncoderPlugin`, `MediaPlugin`) live in `libkanso_media_plugin.so`.
The app and the add-on share that typeinfo so `dynamic_cast` in
`AddOnManager` sees one class. The static media archive does not
contain a second copy.

## Kernel team

`B_SYSTEM_TEAM` is 2, Linux `kthreadd`. Kanso's kernel team is 1. On
Linux pid 1 is `/sbin/init`, a user process, so the constant cannot
stay 1. Every caller rebuilds against the header.

A task is a kernel thread when `PF_KTHREAD` (`0x00200000`) is set in
field 9 (`flags`) of `/proc/<pid>/stat`. `kthreadd` has the flag.
An empty cmdline or a parent of 2 is not the test. `stat` priority and
nice are signed. An unsigned parse stops at the minus and drops
`starttime`.

`get_next_team_info` returns team 2 once, then every pid that is not a
kernel thread. `get_team_info(2)` reports `args` and `name`
`kernel_team`, `argc` 1, `uid` and `gid` 0, `thread_count` equal to the
number of `PF_KTHREAD` tasks, and `parent` -1. `kthreadd`'s parent is
swapper (pid 0). That is not a team, and 0 would mean `B_CURRENT_TEAM`.

`team_info` has no memory field. Kernel-thread `VmRSS` is 0, so the
kernel memory is not a sum of those RSS values. The meaningful figure,
which is not stored on the team, is `/proc/meminfo` `SUnreclaim` +
`KernelStack` + `PageTables` + `VmallocUsed` + `Percpu`.
ProcessController's memory bar reads areas, and `_get_next_area_info`
rejects a team other than the caller, so the kernel row's memory bar
stays empty.

`get_team_info` of any other kernel pid is `B_BAD_TEAM_ID`. That thread
belongs to team 2. `get_next_thread_info(B_SYSTEM_TEAM)` walks every
kernel thread: `team` 2, the pid as the thread id, the name from
`/proc/<pid>/comm`, state and priority from `stat`, and
`user_time` / `kernel_time` from `utime` / `stime`. A comm longer than
31 characters is cut to `thread_info.name` (`B_OS_NAME_LENGTH` includes
the trailing NUL). `get_thread_info` of a kernel pid reports the same
team. A negative `stat` priority is
real-time. nice 0 is `B_NORMAL_PRIORITY`. nice -20 stays above idle, so
a kworker is not drawn as an idle thread. State `I` (idle kworker) is
`B_THREAD_ASLEEP`.

`get_team_usage_info` of team 2 sums those threads (`utime`/`stime`, or
`cutime`/`cstime` for `B_TEAM_USAGE_CHILDREN`). It does not use
`kthreadd`'s `cutime`, which counts waited-for children rather than the
live kernel threads. Usage of another kernel pid is `B_BAD_TEAM_ID`.

A non-kernel process with an empty cmdline (a zombie, or a process that
cleared argv) takes `args` from `/proc/<pid>/comm`. If that is empty
too, `args` is `team`. `argc` is then 1. `comm` holds at most 15
characters.

`kill_team`, `send_signal`, `kill_thread`, and `set_thread_priority` of
team 2 or of a kernel thread return `B_NOT_ALLOWED` and do not signal.
`kill_team` checks before `pidfd_open` and again before
`pidfd_send_signal`. `send_signal` is still `tgkill` inside this
process. Kanso's `thread_check_permissions` refuses the same four
operations on the kernel team with `B_NOT_ALLOWED`.

The reply team stored when `MessageAdapter` converts a `KMessage` is a
marker. `BMessage::SendReply` connects to the abstract socket
`kanso/<uid>/<team>/<port>`. `kthreadd` does not listen, so the connect
fails and the reply is not delivered to pid 1. Shutdown keeps team 2 in
the vital set (`TRoster::GetShutdownApps`). Other kernel threads are
not teams, so the quit walk does not see them.

ProcessController subtracts `get_thread_info(1 .. cpu_count)` from the
kernel team's usage and treats that sum as idle time. On Kanso those
ids are the per-CPU idle threads, and the CPU 0 idle thread is
`B_SYSTEM_TEAM`. On Linux tid 1 is init's main thread and tid 2 is
`kthreadd`. Their time is not idle time. The kernel row shows kernel
time outside those low tids.

## Mount server (MOUNT)

`mount_server` lists partitions from `/sys/class/block` and libblkid. Directory
names come from `getdents64`. The kit include path has Kanso's `dirent.h`,
whose `d_name` is not at glibc's offset, so `readdir` would see no names.
It
does not implement `BDiskDevice`, `BDiskDeviceRoster`, or `BPartition`,
and it does not parse `/proc/self/mountinfo` itself. A mounted volume is
`list_unique_volumes` plus `fs_stat_dev` (`device_name` is the mount
source). The desktop rule stays `classify_desktop_volumes`.

`kGetMountablePartitions` (`'gmpt'`) is the one new request. The reply
holds a `partition` message for each block device the scan kept:
`device` (path), `label`, `fs_type`, `size` (int64 bytes), `mounted`
(bool), and `device_id` (int32) when that device is mounted. The int32
is the same truncated wire as `BVolume::Device` /
`KansoDeviceFromWire`. Tracker's Mount menu lists unmounted rows from
this reply. It still uses `BVolumeRoster` only for a mounted desktop
volume the scan did not already name.

`kMountNotice` (`'mntx'`) carries `text`. Tracker shows that string.
The server sends it when a mount fails and the request had no reply
waiting (hotplug, boot, or the settings button's `kMountAllNow`). A
menu action waits and shows the reply's `error` string instead.

`kVolumeMounted` stays in the header. Nothing sends it, and Tracker
does not handle it.

`autoMountAllBFS` and `initialMountAllBFS` are stored false. A BFS-only
automount is "Don't automount". A BFS-only boot choice is "Only the
boot disk". Tracker greys those two radios. There is no BFS and no HFS.

Mount options are `nosuid,nodev`. `noexec` is not set: a Kanso disk is
where its applications live. A device sysfs reports `ro`, and iso9660
or udf, are mounted read-only. The mount point is `/media/<label>` (or
the device name). `/run` is not used, because `classify_desktop_volumes`
hides it. The server removes a mount directory only when it created
that directory. `umount2` is called with no flags. `MNT_DETACH` is not
used. Tracker posts the unmount and returns to the menu first: menu
tracking otherwise still has the volume directory open, and Linux
returns EBUSY. A busy unmount is retried for a fraction of a second. An unclean filesystem is the `mount(2)` error shown to the user.
Nothing runs fsck.

`CDROMEJECT` runs only for optical media (sysfs `device/type` 5, or
`sr*`) and only when `ejectWhenUnmounting` is set on a user unmount.
Other media are not ejected. A hotplug remove does not eject.

The server does not add a second uid check. `port.cpp` `TakeControl`
rejects a peer uid that is not the server euid. Init runs the server
as root, and Tracker runs as root.

Loop, ram, `dm-`, zram, nbd, and floppy names are skipped. A whole disk
that has a child partition is skipped. Swap, `crypto_LUKS`,
`LVM2_member`, and `linux_raid_member` are not mounted. The boot device
(the mount at `/`) is never mounted or unmounted by the server. Linux
names that mount `/dev/root`, which is not a device node. The server
resolves it with the dev_t `list_unique_volumes` already returned,
matched to the block device's rdev. It does not parse mountinfo itself.
`SAFEMODE=yes` disables automount. An explicit `kMountVolume` or
`kMountAllNow` still mounts what `ShouldMount` allows.


## Mail

Saved messages are files with typed attributes (`MAIL:subject`,
`MAIL:status`, `MAIL:flags`, and the rest of `E-mail.h`). There is no
BFS index. `fs_create_index` stays `B_UNSUPPORTED`. Mail calls it and
ignores the status. Finding mail is `_kern_open_query`, which walks the
volume and reads the same xattrs `fs_write_attr` writes. The predicate
subset is `==` / `=` (string `=` is a glob, `*` and `?` and a simple
`[abc]` class), `!=`, `<`, `>`, `<=`, `>=`, `&&`, `||`, `!`, and
parentheses. `name` is the filename. `size` and `last_modified` come
from `stat`. Other names are attributes. A missing attribute does not
match. The result dirent's `d_pdev`, `d_pino`, and `d_name` are the
file's real parent, so `BEntry` can open it. Live queries are not
pushed; a later `Fetch` sees the tree as it is then.

`passwd_crypt` in the mail kit is the upstream XOR with the fixed key
`Dr. Zoidberg Enterprises, BeMail`, truncated to 32 bytes, stored as
`B_RAW_TYPE`. It hides the password from a casual reader of the settings
file. It is not a KDF and it is not an OS keystore.

`BSecureSocket` calls `SSL_CTX_set_default_verify_paths`, which uses
`SSL_CERT_FILE` / `SSL_CERT_DIR` or OpenSSL's compiled default. The
guest test trusts a local CA by installing it on that path. No package
was added to the default image for a mail server.

`spamdbm` is the Bayesian server (`application/x-vnd.agmsmith.spamdbm`).
The inbound `spam_filter` add-on does not link it. It scripts
`SpamString`, `GenuineString`, and `EvaluateString`, and launches the
binary from `B_SYSTEM_BIN_DIRECTORY` (`/usr/lib/kanso/bin/spamdbm`, a
symlink to `/usr/bin/spamdbm`). Command-line mode trains and scores,
then quits. A launch with no arguments is the long-running server and
opens the database window. `InstallThings` asks `fs_stat_index` before it creates anything.
Kanso returns `B_UNSUPPORTED`, not `B_ENTRY_NOT_FOUND`, so the command
does not call `fs_create_index` and still returns success. The indexes
are not created. The same command registers the `MAIL:classification`
and `MAIL:ratio_spam` descriptions with the MIME database. Queries
find those attributes by scanning. `InstallThings` walks `next_dev`
until `(dev_t)-1`. That comparison has to be an inequality: `dev_t` is
unsigned on glibc, and `>= 0` never ends. The inbound
filters that are built are `MatchHeader`, `NewMailNotification`, and
`SpamFilter`. `Fortune` is built as a small outbound filter. The
protocols are IMAP, POP3, and SMTP, as modules under
`/usr/lib/kanso/add-ons/mail_daemon/`. `mail_daemon` is an Init service
at priority 55, `depends_on` `app_server`, `run_as` root, restart
`always`. Deskbar does not publish a service socket, so the daemon
waits for `BDeskbar::IsRunning` before it adds the replicant.

## Iceweasel

Iceweasel ESR 153.5.1 is a Linux program (`OS_TARGET=Linux`, glibc, epoll,
the Linux sandbox) whose widget toolkit is `kanso`. `XP_KANSO` and
`__KANSO__` are not defined. Windows, views, clipboard, file panels, IME,
cursors, and drag-and-drop are the Kanso widget in `widget/kanso`, linked
against `libbe`. The fork's Kanso POSIX workarounds (libroot, missing
syscalls, BSD sockets) are not applied. They are kept under
`src/kanso/apps/iceweasel/patches/dropped/`.

`flat/dirent.h` is the Kanso `struct dirent`. Firefox compiles with
`-I flat` and `-DMOZILLA_CLIENT`, and `system_wrappers/dirent.h` does
`#include_next <dirent.h>`, so that layout was how `readdir` results were
read. `d_name` is at a different offset than glibc's, directory names came
back chopped, and `firefox.js` never loaded. The header now `include_next`s
glibc when `MOZILLA_CLIENT` is set, and it does not define `_DIRENT_H` on
that path. Tracker still sees `d_pdev` and `d_pino`.

Audio is cubeb's ALSA backend and the image's libasound. The fork's
`cubeb_kanso.cpp` is not built. WebGL uses EGL, so
the fork's `BGLView` provider is not built. A second launch is a second
process: the fork's single-instance code uses Kanso ports, and the Linux
remoting code is the GTK one. The widget includes `<game/WindowScreen.h>`.
That header is the existing `set_mouse_position()` declaration.
`BWindowScreen` is not declared.

Locales come from `setlocale`. The GTK locale backend is not linked.
Text uses fontconfig and freetype. fontconfig is not in the sysroot; the
build produces it and the stage step installs the shared library. FreeType
gamma defaults to off (`-1`) and fontconfig keeps three generic
substitutions, the same defaults the Linux GTK build uses. The content
process receives hinting and subpixel order in `SystemFontOptions`. The
parent fills that from `get_hinting_mode` and `get_subpixel_antialiasing`.

The parent UI thread uses Chromium's `MessagePumpDefault`.
`MessagePumpForUI` is the GTK glib loop and is not built. `BApplication`
stays on its own thread. `nsAppShell` waits on a Kanso port, and the
Gecko thread drains that port between tasks. Child processes use the
Linux fork/exec launcher. `GTK_IM_MODULE` and `NO_AT_BRIDGE` are not set.
Profile directories use the Linux XDG paths (`XDG_CONFIG_HOME`,
`XDG_CACHE_HOME`, and the legacy `~/.mozilla` fallback). That code is
the GTK build's basedir logic, compiled here without GTK.

Gamepad and webserial stay the Linux backends. Both include glib, so the
sysroot gets glib 2.80.5 (libffi and libpcre2-8 with it). GTK is not
linked. Gamepad enumeration is libudev, loaded with `dlopen` of
`libudev.so.0` or `libudev.so.1`. The image has no libudev and no udev
daemon, so gamepads are not listed. Webserial scans `/dev` when that
`dlopen` fails. Neckowifi is off: it needs DBus, and the image has none.
`libxul` links `libkanso` for the ports, semaphores, and threads the
widget calls. `libbe` does not export those symbols. It also links glib
for that gamepad and webserial code. Process and CPU time come from the
Linux `/proc` reader. GPU time is not reported.

WebGPU canvases present by readback. The DMA-BUF swapchain is the GTK
widget's GBM path (`widget/gtk` dlopens `libgbm.so.1`). It is not built
with the Kanso widget. The Linux wgpu entry points stay and report that
no DMA-BUF texture exists.

## OpenGL

Mesa's Gallium drivers are radeonsi, r600, iris, crocus, nouveau, virgl,
and swrast, which is the software renderer. The Vulkan drivers are RADV,
ANV, hasvk, and lavapipe, which is the software one.

GPU kernel drivers are modules (`amdgpu` with SI and CIK, `radeon`,
`i915`, `nouveau`, `virtio-gpu`, `bochs`). Linux 6.6.18 has no Xe driver,
so Intel uses i915. Firmware is read from `/lib/firmware` after the root
filesystem is mounted. Init coldplugs modules from `/sys` modaliases
before app_server, because there is no udev. GCN 1.0 and 1.1 bind to
amdgpu (`si_support=1 cik_support=1`); radeon keeps older cards.

With no usable GPU, app_server keeps drawing on the framebuffer
(simpledrm's firmware fb, or the display driver's fbdev emulation once
that module has bound). `BGLView` does not check which renderer Mesa
offers, so it accepts the software one. It returns `B_ERROR` when there is
no EGL display or EGL cannot initialize, and `B_UNSUPPORTED` for option
bits it does not support, when EGL has no desktop OpenGL, and when the
framebuffer is incomplete.

app_server presents through DRM/KMS when `/dev/dri/cardN` is the device
behind `/dev/fb0`. It scans out an XRGB8888 dumb buffer on that CRTC
and page-flips when the driver accepts it. `drmModeDirtyFB` runs after
each copy. `ENOSYS` and `EOPNOTSUPP` mean the driver does not need it.
`EINVAL` is logged once and the next frame tries again. `KANSO_HW=fbdev`
keeps the fbdev mapping. With no card, or if modeset fails, the desktop
stays on `LinuxFBHWInterface`. Nothing listens for monitor hotplug: a
display that goes away and comes back stays on the last mode until
app_server starts again.


## Native SDK

The development image installs the flat Kanso headers at
`/usr/include/kanso`. They are not copied into `/usr/include`, so
`<String.h>` does not shadow `<string.h>`. `find_package(Kanso)`
provides `Kanso::be` (`/usr/lib/libbe.so`) and that include directory.
`cmake -B build -S .` needs no extra `-I`, `-L`, or
`CMAKE_SYSTEM_NAME`. The toolchain file leaves the build native.

The native gcc is configured `--with-arch=x86-64 --with-tune=generic`.
The toolchain file sets the same flags in `CMAKE_C_FLAGS_INIT` and
`CMAKE_CXX_FLAGS_INIT`. The clang wrapper passes them on the command
line. `rustc` and `cargo` set `RUSTFLAGS=-C target-cpu=x86-64` only
when `RUSTFLAGS` is unset.

when `RUSTFLAGS` is unset. The official 1.74.1 libLLVM is BOLTed, and
its new `.text` is 0x5418 bytes off the executable `PT_LOAD`. Without
the install-time copy in `fix-llvm-init.py`, `rustc` SIGSEGVs in
`DT_INIT` before `main`. `-C target-cpu` does not affect that, because
the fault is in the compiler's own library, not in the code it emits.

`-lpthread`, `-lrt`, `-ldl`, `-lutil`, and `-lanl` resolve to 8-byte
archives. The functions are in libc. A link that expects
`libpthread.so` as a linker script will not find one.

`pip` is installed with `no-index`, so it does not contact the network.
A user who wants an index passes
`pip install --no-no-index --index-url https://pypi.org/simple PKG`.

Compile jobs default to one per 1.5 GiB of `MemTotal`, at least 1,
never more than `nproc`. An 8 GB machine with 6 cores gets 5. A 4 GB
guest gets 2. The make, cmake, and ninja wrappers apply that cap,
because a non-interactive ssh shell does not read `/etc/profile`.

## Sound (AUD-001)

PipeWire is the desktop device. The presenter opens one playback stream
and one capture stream. Exclusive ALSA is the other backend of that same
presenter. `KANSO_AUDIO_BACKEND=alsa` forces it, `=pipewire` forces
PipeWire, and the default is PipeWire when `/run/user/0/pipewire-0`
exists. They do not run at once. A failed PipeWire open does not then
open the hardware.

`kanso-audio-policy` is the session policy. PipeWire is built with an
empty session-manager list, so nothing else links streams. The policy
reads jack sense and HDMI ELD, writes `/var/kanso/audio/outputs`, and
sets `default.audio.sink` to `kanso-play-<card>-<device>` for the chosen
output. Every other playback and capture device is its own node and
stays usable. A saved id in `/var/kanso/audio/override` wins while that
output is still listed. PipeWire restarts only when the device set
changes. Per-output levels live in `/var/kanso/audio/volumes` and are
shown in Media preferences and the Deskbar volume window. The system
Master stays the Kanso mix. WirePlumber is not installed.

`media_addon_server` is the same process as `media_server`. The signature
is `application/x-vnd.Be.media-server`. `BMediaRoster::IsRunning()` checks
that signature only. The add-on port is still published as
`__media_addon_server_port`. There are no dormant nodes:
`GetDormantNodes` returns `B_NOT_SUPPORTED`, and
`InstantiateDormantNode` returns `B_NAME_NOT_FOUND`, because the server
does not know the flavor. `system_beep` and `add_system_beep_event` message
`application/x-vnd.Be.media-server`.

A time source in another team imports the performance page from the
abstract service `timesource-<id>`. The message is the four bytes
`0x54535243` plus the memfd. Areas are process-local, so
`SERVER_GET_SHARED_BUFFER_AREA` answers `B_NOT_SUPPORTED` and each team
keeps a private buffer list. `SendBuffer` copies samples into the connection ring
and, when the destination team is a different team, recycles the buffer
in the producer. `play_sound` sends the path to the media server.
`stop_sound` sends `stop`. `wait_for_sound` returns `B_OK` without waiting
for the last sample. A system sound that is not 16-bit PCM plays a short
440 Hz tone.
