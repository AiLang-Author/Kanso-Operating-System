# Native toolchain (SELFHOST)

A Kanso machine builds Kanso software on itself. The normal image stays
the lean defconfig. The toolchain, the SDK, Rust, and clang live on a
second image built from that defconfig plus
`config/buildroot/configs/kanso_dev.fragment`.

Buildroot 2024.02 has no `BR2_PACKAGE_GCC_TARGET`. The gcc package is
the cross compiler only (`gcc-initial` and `gcc-final`).

## Dev image

`scripts/kanso-buildroot-dev.sh` configures `~/kanso-br-dev` from
`kanso_qemu_x86_64_defconfig`, merges the fragment with
`merge_config.sh -m`, then runs `olddefconfig`. It refuses
`savedefconfig`, so the lean defconfig is never rewritten. Download
cache and ccache stay shared with the lean build (`~/buildroot/dl`,
`~/.buildroot-ccache`). `~/kanso-br` is not used.

The fragment turns on `BR2_PACKAGE_KANSO_DEV`, sets the rootfs to 8G
(the lean image stays 2G), and sets `BR2_JLEVEL=2`. One package builds
at a time. libLLVM's link is several gigabytes; two of those fit in
this host's RAM.

`BR2_PACKAGE_KANSO_DEV` selects the pieces. Packages Buildroot already
builds for the target are selected as-is: binutils (with the target
binaries), bash 5.2.15 in `/bin/bash`, cmake and ctest, pkgconf, flex's libfl, libtool, make, perl,
python3 and pip, git, patch, diffutils, tar, xz, zstd, gtest, clang
(which selects LLVM 15), gmp, mpfr, mpc, zlib. Patch, diffutils, and
tar also need `BR2_PACKAGE_BUSYBOX_SHOW_OTHERS`, which the dev package
selects. BusyBox stays on the image.

Packages Buildroot 2024.02 builds only for the host are external
packages under `config/buildroot/package/`:

| Package | Version | What it is |
| --- | --- | --- |
| kanso-gcc | 13.2.0, same as the cross gcc | Native gcc and g++ |
| kanso-m4 | 1.4.19 | m4 |
| kanso-autoconf | 2.72 | autoconf |
| kanso-automake | 1.16.5 | automake |
| kanso-bison | 3.8.2 | bison, built with `make -j1` |
| kanso-flex | 2.6.4 | `/usr/bin/flex`. Buildroot's flex package is `--disable-program` |
| kanso-ninja | 1.11.1 Kitware jobserver fork | ninja |
| kanso-rust | 1.90.0 official tarball | rustc and cargo |
| kanso-sdk | — | headers, CMake package, wrappers |

## Native gcc

`kanso-gcc` is a cross build of a native compiler: `--build` is the
host, `--host` and `--target` are `x86_64-buildroot-linux-gnu`. It is
not a Canadian cross. Configure uses `--with-arch=x86-64
--with-tune=generic`, `--enable-languages=c,c++`,
`--disable-bootstrap`, `--disable-multilib`, and disables libsanitizer,
libgomp, libquadmath, libssp, libitm, libvtv, lto, and plugins. The
build is `make all-gcc` and `make install-gcc`. The compiler just
produced cannot run on the build machine, so it does not build libgcc
or libstdc++. Those already exist from the cross toolchain. The SDK
copies the cross compiler's private directory
(`crtbegin*`, `libgcc.a`, `libgcc_eh.a`) and the C++ headers onto the
target. `--with-as` and `--with-ld` are not passed: those would bake
the host cross-binutils path into the driver. On Kanso, gcc finds
`/usr/bin/as` and `/usr/bin/ld`.

cc1 links the target gmp, mpfr, and mpc (`libgmp.so.10`,
`libmpfr.so.6`, `libmpc.so.3`). The same Buildroot 13.2.0 patches are
applied. The tarball is the one already in `~/buildroot/dl/gcc`.

## Rust and LLVM

Clang is Buildroot's target clang 15, which selects target LLVM 15
with the X86 backend. That also builds host LLVM, which the target
clang link needs. Buildroot's clang package then deletes
`/usr/bin/clang*` and `/usr/lib/clang` from the target, because it
does not expect the driver to be used there. Staging still has both.
The SDK hook copies `clang-15` and the resource directory back before
`fix-rpath` runs, and clears the host sysroot out of the driver's
RPATH. The binary is the small driver linked to `libclang-cpp.so.15`
and `libLLVM-15.so`, which stay on the target. The clang wrapper and
`clang.kanso.cfg` pass `-march=x86-64 -mtune=generic`. `clang++` is a
symlink to the wrapper; `exec -a` keeps argv0 so the language mode
stays C++.

Rust is the official `rust-1.90.0-x86_64-unknown-linux-gnu` tarball.
Firefox 153.5.1 requires at least 1.90.0. There is no target rustc
package in Buildroot 2024.02. `install.sh` is run with
`--prefix=/usr --destdir=TARGET --disable-ldconfig
--components=rustc,cargo,rust-std-x86_64-unknown-linux-gnu`. The
`rustc` driver, `libstd`, `librustc_driver`, and
`libLLVM.so.20.1-rust-1.90.0-stable` have no
`GNU_PROPERTY_X86_ISA_1_NEEDED` note above the x86-64 baseline, and
`rustc --version` runs on SSE2. Wrappers set `RUSTFLAGS=-C target-cpu=x86-64`
when the variable is unset, so programs this rustc builds stay on the
baseline too. Docs and the rustlib src tree are not installed.

`fix-llvm-init.py` still runs after `install.sh`. The 1.74.1 tarball's
`libLLVM-17-rust-1.74.1-stable.so` was rewritten by llvm-bolt: the new
`.text` sat 0x5418 bytes before the file offset of the executable
`PT_LOAD`, glibc executed the wrong bytes, and `rustc` SIGSEGVed in
`DT_INIT`. The 1.90.0 library's section file offsets already match
that segment, so the script prints `no bolted shift` and does not
rewrite it. The same tarball ships an ld script named
`libLLVM-20-rust-1.90.0-stable.so`; the script skips non-ELF files.
`DT_INIT_ARRAY` is left alone.

## Firefox 153 host tools

Firefox 153.5.1 reads its minimums from the tree: rustc 1.90.0,
clang 19.0, cbindgen 0.29.4, Node 12.22.12, Python 3.9. Perl is
not in that list, and this root did not have it. The Rust build
needs it. These are installed on this dev root. They are not new
Buildroot packages. `kanso-rust` is the recipe that changed.

| Tool | Version | What was installed |
| --- | --- | --- |
| rustc, cargo | 1.90.0 | Official tarball. No ISA note above the baseline, and `rustc --version` runs here. Wrappers still force `-C target-cpu=x86-64`. |
| clang, clang++ | 21.1.8 | Official `LLVM-21.1.8-Linux-X64` build. The driver is one binary and does not use a separate libLLVM. The wrapper passes `-march=x86-64 -mtune=generic` and `--gcc-install-dir` for Kanso GCC 12.3.0 (`x86_64-buildroot-linux-gnu`). `libclang.so.21.1` is in `/usr/lib` for bindgen. `/usr/lib/libLLVM.so` still points at LLVM 15. |
| node | 22.24.0 | Official `linux-x64` tarball. Above the 12.22.12 floor. |
| cbindgen | 0.29.4 | `cargo install` with this rustc, so the binary is `target-cpu=x86-64`. |
| perl | 5.42.2 | Built here with `-march=x86-64 -mtune=generic` and `prefix=/usr`. `readelf -n` says `x86-64-baseline`. |
| python3 | 3.11.8 | Already on the root. Mach wants 3.9 or newer. |

## SDK

`/usr/lib/cmake/Kanso/KansoConfig.cmake` defines `Kanso::be`.
`/usr/share/kanso/kanso-sdk.cmake` is the toolchain file. It does not
set `CMAKE_SYSTEM_NAME`. It sets `CMAKE_C_FLAGS_INIT` and
`CMAKE_CXX_FLAGS_INIT` to `-march=x86-64 -mtune=generic`, and it sets
`CMAKE_BUILD_PARALLEL_LEVEL` from `/usr/lib/kanso/kanso-jobs`.

`kanso-jobs` is one compile job per 1.5 GiB of `MemTotal`
(1572864 KiB), at least 1, never more than `nproc`.

| Machine | RAM | Cores | Jobs |
| --- | --- | --- | --- |
| Phenom II X6 1055T | 7.8 GiB | 6 | 5 |
| 8 GiB, any core count at least 5 | 8 GiB | — | 5 |
| QEMU guest used for the proof | 4 GiB | 4 | 2 |
| This build host | 31 GiB | 8 | 8 |

The make, cmake, and ninja wrappers apply the same cap when the user
did not pass `-j` and `MAKEFLAGS` has no jobserver. They also export
`CMAKE_BUILD_PARALLEL_LEVEL`. The cmake wrapper points
`CMAKE_TOOLCHAIN_FILE` at the SDK file unless the command already names
one. Non-interactive ssh does not source `/etc/profile.d`, which is why
the wrappers exist. A login shell also exports the toolchain file and
the parallel level.

Buildroot's `target-finalize` deletes `/usr/include`, every `*.a`, and
every `*.cmake` after `TARGET_FINALIZE_HOOKS`. A copy made from a
package hook does not survive into the image. `post-build.sh` runs
after that purge and, only when `/usr/bin/gcc` is already on the
target, puts the SDK back. The lean image has no native gcc, so the
same script leaves it unchanged.

That restore copies glibc headers, the C++ headers, the text linker
scripts (`libc.so`, `libm.so`), `crt*.o`, and `*_nonshared.a` from
staging. It also copies the 8-byte glibc compatibility archives
(`libpthread.a`, `librt.a`, `libdl.a`, `libutil.a`, `libanl.a`). Since
glibc 2.34 those libraries live in libc, and `-lpthread` still has to
find the empty archive. `libgcc_s.so` on the target is a linker script
that pulls in `libgcc.a`, so that archive has to sit in the gcc
private directory.
GTest's static libraries and its CMake package are copied too; the
image build sets `FETCHCONTENT_FULLY_DISCONNECTED`, and an installed
GTest wins over FetchContent. pkg-config files under `usr/lib/pkgconfig`
are copied. `*.la` files are not. `KansoConfig.cmake` and
`kanso-sdk.cmake` are installed again because the purge removes them.

Buildroot's cmake package deletes `/usr/bin/cmake` after install and
keeps ctest. The cmake build directory's `bin/cmake` is the target
binary, so it cannot run the install script on the build machine.
`post-build.sh` replays `cmake_install.cmake` with `/usr/bin/cmake`
and then deletes Help, completions, and editors. The cmake wrapper is
installed after that restore.

Autotools shebangs that captured the host perl or m4 are rewritten to
`/usr/bin/perl` and `/usr/bin/m4`.

`/etc/pip.conf` sets `no-index` and disables the version check. See
`docs/plan/API_DIFFERENCES.md` (Native SDK).

Examples are installed at `/usr/share/kanso/examples/selfhost`: a C
hello, a C++ hello, a small autotools project, and a CMake Kanso app.

## Building on Kanso

```sh
gcc -o hello hello.c
g++ -o hello hello.cpp
cd autotools && autoreconf -fi && ./configure && make
cmake -B build -S hello-kanso && cmake --build build
```

The Kanso app is `application/x-vnd.kanso-selfhost-hello`. It opens a
titled window and draws a yellow view. `Draw` writes
`/tmp/selfhost-drawn` after the pixels are painted.

libkanso, without the kits and without Init:

```sh
cmake -S . -B build \
  -DKANSO_BUILD_KITS=OFF \
  -DKANSO_LINK_PROGRAMS=OFF \
  -DKANSO_BUILD_TESTS=ON \
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build
ctest --test-dir build
```

Init is built when `AILANG_COMPILER` exists. The default path is
`/home/bob/Ailang-Self-Hosting-/ailang.x`. `ailangc.sh` reads `Librarys`
from the directory that contains that binary and replaces `Library.Hash`
with `src/kanso/init/ailang-lib/Library.Hash.ailang`, because the
upstream hash uses the SSE4.2 `crc32` instruction. The compiler in
`~/Ailang-Self-Hosting-` is a static ELF with no dynamic linker. Copy
`ailang.x` and `Librarys` together. The `Librarys/Ecu` symlink points
outside that tree and is not needed to compile Init.

On the QEMU guest (`-cpu phenom`) `ailang.x --help` reports
`ISA native level=0`. The same compiler compiled the stub in 4 s, the
service daemon in 10 s, and `Init.ailang` in 10 s.
`KANSO_INIT_TEST=1 KANSO_PG_EXTERNAL=1 KANSO_BOOTSTRAP_ONLY=1` ran the
new `kanso-init`, printed the schema bootstrap, and exited 0. A scan of
that ELF found no `crc32`, `pcmpestri`, or `pshufb` bytes. The stub
printed `start unnamed uid=0` and kept running. `/sbin/init` on the
image is still the host-cross-built binary.

`tests/run_init_tests.sh` is a bash script and calls `timeout`. The dev
image has bash and does not have `timeout`, and `initdb` refuses to run
as root, so `init_lane`
was not run on the guest. PostgreSQL 16.1 is already installed at
`/usr/bin/postgres`, and the guest's own database is listening on
`127.0.0.1:5432`. The bootstrap above talked to that database; the seed
statements are `ON CONFLICT DO NOTHING` except Deskbar's `depends_on`,
which is set to `app_server`.

The Phenom at `10.42.0.240` boots the lean 2G root. The dev toolchain
lives on the 16G partition `sda3`. A chroot there sees `gcc -dM` define
`__SSE__` and `__SSE2__` only. `ailangc.sh` passes `-march=sse2`, and
rebuilding Init printed `[ISA] -march level=0`. The kits-on build with
programs linked produced 109 apps under `kanso-bin`, including Deskbar,
plus `PoorMan.so` and `kanso-rc`. The last resume, after the objects
through the PoorMan link were already built, took 27 s. The lean root's
`libc` was not replaced.

## Proof

QEMU uses `run-qemu.sh --tcg --cpu phenom`. KVM cannot virtualize the
Phenom model on this host: the host CPU has no SSE4a, and `-cpu phenom`
requires it. `--tcg` is software emulation. `--memory` and `--smp`
default to 2G and 4, which is the shared guest's command line when
those flags are omitted. The proof guest uses 4G and 4 cpus so the job
cap is 2, on its own SSH port and monitor socket.

The Phenom is `root@10.42.0.240` on the ethernet port `enp6s0`. The
toolchain is copied onto the running system after `resize2fs` grows the
root filesystem. The running system has no `rsync`. BusyBox `tar -k`
errors on an existing symlink (`./lib64` → `lib`) and writes nothing.
GNU tar from the dev tree (`bin/tar`, which needs only `libc.so.6`)
extracts with `--skip-old-files`, so the running `libc.so.6` and
`ld-linux-x86-64.so.2` stay the files that were already mapped.

`--skip-old-files` also keeps a BusyBox applet when a GNU tool has the
same path. CMake calls `ar -q`. BusyBox `ar` rejects `-q`, so the
extract has to overwrite those applets in a second pass with no
`--skip-old-files`: `bin/tar` and `usr/bin/ar`, `strings`, `diff`,
`cmp`, `patch`, `xz`, `xzcat`, `unxz`, `bunzip2`, `bzcat`, `lzma`,
`lzcat`, `unlzma`. The same second pass replaces the make, cmake,
ninja, clang, rustc, and cargo wrappers, plus `flex` and `lex`,
because a later copy must not leave the previous wrapper in place.

## Sizes

Measured on the dev output `~/kanso-br-dev` after the image build.
The rust rows are that 1.74.1 image. The recipe is now 1.90.0, and
this image has not been rebuilt.
`du` reports disk use. The rootfs is an 8G sparse ext2; `stat` block
count times 512 is the allocated size.

| Path | Size |
| --- | --- |
| `target/` | 1.1G |
| `images/rootfs.ext2` apparent | 8.0G |
| `images/rootfs.ext2` allocated | 1256456192 bytes (about 1.2G) |
| `images/bzImage` | 13M |
| `target/usr/bin` | 117M |
| `target/usr/include` | 97M |
| `target/usr/lib` | 514M |
| `target/usr/lib/rustlib` | 130M |
| `target/usr/lib/libLLVM-17-rust-1.74.1-stable.so` | 119M |
| `target/usr/bin/cargo.kanso` | 25M |
| `target/usr/bin/rustc.kanso` | 476K |
| `target/usr/lib/libLLVM-15.so` | 55M |
| `target/usr/lib/libclang-cpp.so.15` | 53M |
| `target/usr/libexec/gcc` | 65M |
| `target/usr/lib/gcc` | 15M |
| `target/usr/bin/gcc` | 1.3M |

## Build times

QEMU guest: TCG, `-cpu phenom`, 4G RAM, 4 cpus, so the job cap is 2.
Phenom: 7.8 GiB, 6 cpus, job cap 5. The clock is whole seconds, so a
0 is under one second and is written `<1 s`.

| Step | QEMU | Phenom |
| --- | --- | --- |
| hello C | 5 s | <1 s |
| hello C++ | 26 s | 1 s |
| clang hello | 6 s | <1 s |
| rustc hello | 9 s | <1 s |
| autotools | 119 s | 4 s |
| Kanso app cmake | 69 s | 1 s |
| libkanso cmake | 55 s | 1 s |
| libkanso build | 1927 s | 20 s |
| libkanso ctest | 110.62 s, then Stress32x10k 182.83 s | 6 s |

The Phenom libkanso cells are a clean configure, build, and ctest in
an empty directory: 138 of 138 passed. An earlier build had already
linked `libkanso.so` and then stopped because `/usr/bin/ar` was still
BusyBox and rejected `ar -q`. After GNU ar replaced that applet,
resuming the same directory took 14 s and its ctest also passed 138
of 138 in 6 s.

The Kanso app painted. `/dev/fb0` contained the yellow pixel
(255, 220, 40) and `Draw` wrote `/tmp/selfhost-drawn`.

`L3_Sem.Stress32x10k` arms a 10 second `SIGALRM`. Under TCG that
32-by-10000 semaphore loop took 183 seconds, so the default scale
killed it. `KANSO_TEST_TIME_SCALE=20` stretches the watchdog to 200
seconds and the test passed. The other 137 tests passed at scale 1.
On the Phenom, at the default scale, that test passed in 2.22 s on
the clean tree and in 2.13 s on the resumed tree. The other 137 tests
passed with it both times.

`kanso-rc` is compiled only when the kits are part of the build. The
on-target libkanso test passes `-DKANSO_BUILD_KITS=OFF`, and rc links
interface and storage. Buildroot's target flex package is libfl only.
`kanso-flex` installs `/usr/bin/flex` for a native build that does
include the kits.
