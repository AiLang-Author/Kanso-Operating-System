# Third-party code

Kanso OS code is MIT licensed (see LICENSE). A directory may carry the
BSD 3-clause license instead, in its own LICENSE file. Code from other
projects keeps its own license and copyright lines. A file's header and the
nearest LICENSE file decide its terms.

| Component | Where | License |
| --- | --- | --- |
| Haiku (kits, servers, apps the Kanso code is ported from) | `src/kanso/`, `src/haiku-upstream/` | MIT, copyright Haiku, Inc. and its authors |
| Linux kernel | the image's kernel; `src/linux-upstream/` | GPL-2.0 |
| glibc | the image's C library | LGPL-2.1+ |
| Iceweasel (built from Mozilla's Firefox source, unbranded) | `src/kanso/apps/iceweasel/` | MPL-2.0 |
| Mail Hound (built from Mozilla's Thunderbird source, unbranded) | Mail Hound build tree | MPL-2.0 |
| PipeWire's Bluetooth sink and codec table (cut down) | `src/kanso/servers/bluetooth_audio/pipewire/` | MIT, copyright Wim Taymans, Arkadiusz Bokowy and others |
| libvterm | `src/kanso/libs/libvterm/` | MIT |
| Apps with their own LICENSE file (Pulse, Clock, People, Magnify, 2048, ...) | each app directory | as stated there |
| Buildroot packages in the image | the image | each package's license, listed by Buildroot `make legal-info` |

Firefox and Thunderbird are trademarks of the Mozilla Foundation. Kanso
does not use those names or logos for the programs it ships.

The release image carries this file, LICENSE, and Buildroot's `legal-info`
output (license texts and the source list). Source for GPL and LGPL
components in the image is available from the Kanso OS project on request
and alongside each release.
