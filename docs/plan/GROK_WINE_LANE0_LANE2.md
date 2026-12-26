# Grok brief: Wine lane 0 (SDK tools) and lane 2 (GPU grant)

The plan is `~/Kanso-App-Store/docs/plan/WINE_STEAM_LANES.md`. Read its "Security rules" first. This brief is the two lanes that start now, on the PC (10.42.0.240).

Already done by Claude, not part of this brief:
- The image config turns on Vulkan: lavapipe (`BR2_PACKAGE_MESA3D_VULKAN_DRIVER_SWRAST`) and RADV (added to Mesa's driver list in `config/buildroot/external.mk`), `vulkan-loader`, `vulkan-headers`, `vulkan-tools`, `gnutls`, `sdl2`.
- The PC gets those libraries, their headers and `.pc` files, and `vulkaninfo` installed live with the rest of the 678d7e4 update.

Leave alone: the Ardour sandbox (`/data/sandboxes/ardour`), PC Grok's uncommitted media/x11 work in the OS checkout, `src/haiku-upstream`, the signing key.

## Lane 0: the build tools Wine needs, built on the PC

Wine builds its Windows DLLs as PE files, so it needs mingw-w64 cross compilers. DXVK and vkd3d-proton need meson and glslang. The SDK 2026.4 on the PC has gcc 13.2, cmake, ninja, make, flex, bison, pkg-config. It has no perl, autoconf, automake, libtool, meson, glslang, or mingw.

### Step 1. Build natively on the PC

Work in `/data/build/sdk/<name>`, run at `nice -n 19`, jobs as the SDK wrappers cap them. Stage everything into `/data/build/sdk/stage` (a DESTDIR with `/usr` inside) and copy into `/` only after each tool checks out. Write down every configure line; step 2 copies them.

Versions are pinned:

| Tool | Version | Notes |
|---|---|---|
| perl | 5.38.2 | `sh Configure -des -Dprefix=/usr -Dman1dir=none -Dman3dir=none` |
| autoconf | 2.72 | same as `config/buildroot/package/kanso-autoconf` |
| automake | 1.16.5 | same as `kanso-automake` |
| libtool | 2.4.7 | |
| meson | 1.4.x | pure Python. The image has python3 and no pip: unpack to `/usr/lib/meson`, wrapper `/usr/bin/meson` runs `python3 /usr/lib/meson/meson.py "$@"` |
| glslang | 14.x | cmake, `-DENABLE_OPT=OFF -DBUILD_TESTING=OFF` |
| binutils | 2.41 | buildroot's version |
| gcc | 13.2.0 | the SDK's version, C and C++ |
| mingw-w64 | v12.0.0 | headers, crt, winpthreads |

The mingw cross toolchain, once for `x86_64-w64-mingw32` and once for `i686-w64-mingw32`, prefix `/usr`:
1. binutils `--target=$T --disable-nls --disable-werror --disable-multilib`
2. mingw-w64 headers `--host=$T --prefix=/usr/$T`
3. gcc `--target=$T --enable-languages=c,c++ --disable-nls --disable-multilib --enable-threads=posix --disable-libssp --disable-libgomp --with-arch=` (pentium4 for i686, x86-64 for x86_64), then `make all-gcc install-gcc`
4. mingw-w64 crt `--host=$T --prefix=/usr/$T`, with `--enable-lib32 --disable-lib64` for i686 and `--enable-lib64 --disable-lib32` for x86_64
5. winpthreads `--host=$T --prefix=/usr/$T`
6. gcc `make all install`

**Check, all on the PC:**
- `perl -v`, `autoreconf --version`, `libtoolize --version`, `meson --version`, `glslangValidator --version` answer.
- `x86_64-w64-mingw32-gcc` and `i686-w64-mingw32-gcc` build hello.c and hello.cpp (iostream) into `.exe` files. `file` says PE32+ and PE32.
- A small meson project builds with a mingw cross file (`--cross-file x86_64-w64-mingw32.txt`). Keep both cross files in `/usr/share/kanso/meson/`; DXVK and vkd3d-proton use them.

### Step 2. Make it part of the SDK

Live-built tools are the bring-up, not the product. Turn each one into a buildroot package under `config/buildroot/package/`, in the `kanso-autoconf` style, with the exact configure lines from step 1:
- `kanso-mingw-w64`: one package that builds both triplets (binutils, headers, gcc, crt, winpthreads).
- `kanso-libtool` (if Buildroot's target libtool lacks the scripts), `kanso-meson`, `kanso-glslang`.
- perl, autoconf, automake are already in `BR2_PACKAGE_KANSO_DEV`; check whether the dev fragment's perl is enough before adding a package.

Select them from `BR2_PACKAGE_KANSO_DEV` and list them in `docs/plan/SELFHOST.md`. Commit and push the package files. The dev host builds the SDK 2026.5 release from them; do not run buildroot on the PC, and do not publish a release.

**Stop after step 2.** Report: each tool's version line, the hello checks, the PE file types, how long the gcc builds took, and the stage size.

## Lane 2: the `gpu` jail grant

Wine bottles need the GPU for Vulkan and OpenGL. Today a jailed program cannot reach it: `kanso-jaild` (`src/kanso/tools/kanso-jaild.cpp`) builds `/dev` with null, zero, random, urandom, and shm only (`BuildDev`, ~line 692), and mounts no `/sys`. That stays the default.

Add one grant, `gpu`. A package asks for it; the jail gives it only when the catalog row carries it.

1. **Package.** A kpac meta field `gpu yes|no`, default `no`, next to `net` (`src/kanso/libs/libkpac`, `kpac_create`, `kpac_read`, the internal struct). `kpac-activate` writes it into the catalog row (`vfs/activate.cpp` ~line 797 writes `net` today).
2. **Catalog row.** Today: `id \t binary \t root [\t yes|no]`, and `FindRow` (~line 400) rejects more than four fields. Add a fifth field, a comma list of grants (`gpu` only for now). Reject any name it does not know. Rows without it are unchanged.
3. **Jail.** With `gpu`, `BuildDev` binds each `/dev/dri/renderD*` node and nothing else. Never `card*` (modesetting belongs to app_server), never `/dev/input`. Mesa's Vulkan drivers find the GPU with `drmGetDevices2`, which reads sysfs. Bind read-only only what that needs: `/sys/dev/char/226:<minor>` for each render node and the PCI device directory it points to (vendor, device, subsystem IDs, `uevent`, `config`, `drm/renderD*`). Nothing else of `/sys`. Find the exact list by running `vulkaninfo` and `eglinfo` in a jail under `strace -f -e trace=%file`.
4. **App Store.** Depot shows "Uses the graphics card" for a package with `gpu yes`, next to the network line.
5. **seccomp.** The jail filter allows `ioctl` already. Do not widen anything else.

**Check:**
- In a jail with `gpu`, `vulkaninfo --summary` lists the AMD Radeon R9 200/300 (RADV HAWAII) and llvmpipe on the PC; `eglinfo` opens radeonsi.
- In a jail without it, the same commands find no AMD device, and `ls /dev/dri /sys` shows nothing.
- `/dev/dri/card1` is never visible in any jail. `kanso-jailprobe` still passes.
- A catalog row with an unknown grant name is refused with a clear reason.
- Host-side unit test for the row parser next to the existing jail tests.

Commit as small commits on main, push, and report the strace list of sysfs paths that went into the bind.
