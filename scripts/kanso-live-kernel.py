#!/usr/bin/env python3
"""Build a second bzImage whose built-in command line is the live one.

The USB kernel's CONFIG_CMDLINE is root=PARTUUID=… . An El Torito boot
gives the EFI stub no load options, so that root= would win. The live
line is the same number of bytes, padded with spaces, and the NUL stays.
The EFI stub and the decompressed kernel each have their own copy, in
x86-stub.o and setup.o. Both are edited, bzImage is linked, then the
objects are restored and bzImage is linked again so the tree's bzImage
stays the USB one.

Usage: kanso-live-kernel.py KERNEL_TREE LIVE_BZIMAGE [USB_BZIMAGE]
"""
import os
import shutil
import subprocess
import sys

OLD = (
    b"root=PARTUUID=52454e4b-2222-4222-8222-222222222222 rw rootwait "
    b"console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0"
)
LIVE = (
    b"kanso.live console=tty0 console=ttyS0,115200 "
    b"amdgpu.cik_support=1 radeon.cik_support=0"
)

# Leaf objects. vmlinux.o and the .stub.o copies are relinked from these.
LEAFS = (
    "arch/x86/kernel/setup.o",
    "drivers/firmware/efi/libstub/x86-stub.o",
)


def live_bytes():
    if len(LIVE) > len(OLD):
        sys.exit("live cmdline is longer than the USB cmdline")
    return LIVE + b" " * (len(OLD) - len(LIVE))


def find_hits(tree):
    hits = []
    needle = OLD + b"\x00"
    for rel in LEAFS:
        path = os.path.join(tree, rel)
        if not os.path.isfile(path):
            sys.exit("missing %s" % path)
        data = open(path, "rb").read()
        start = 0
        found = 0
        while True:
            i = data.find(needle, start)
            if i < 0:
                break
            hits.append((path, i))
            found += 1
            start = i + 1
        if found != 1:
            sys.exit("%s has %d copies of the USB cmdline" % (rel, found))
    return hits


def write_at(hits, blob):
    # blob includes the following byte (the NUL, or we pass the cmdline only
    # and leave the NUL alone).
    by_path = {}
    for path, off in hits:
        by_path.setdefault(path, []).append(off)
    for path, offs in by_path.items():
        data = bytearray(open(path, "rb").read())
        for off in offs:
            data[off:off + len(OLD)] = blob
        tmp = path + ".kanso-tmp"
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
        os.write(fd, data)
        os.close(fd)
        os.replace(tmp, path)


def make_bzimage(tree):
    env = dict(os.environ)
    env.pop("MAKEFLAGS", None)
    env.pop("MFLAGS", None)
    n = os.cpu_count() or 1
    cmd = ["make", "-C", tree, "ARCH=x86_64", "-j%d" % n, "bzImage"]
    host = env.get("HOST_DIR", "")
    if host:
        cross = os.path.join(host, "bin", "x86_64-buildroot-linux-gnu-")
        if os.path.isfile(cross + "gcc"):
            cmd.append("CROSS_COMPILE=" + cross)
        cmd.append("HOSTCFLAGS=-I%s/include" % host)
        cmd.append("HOSTLDFLAGS=-L%s/lib -Wl,-rpath,%s/lib" % (host, host))
        pc = os.path.join(host, "lib", "pkgconfig")
        prev = env.get("PKG_CONFIG_PATH", "")
        env["PKG_CONFIG_PATH"] = pc + (":" + prev if prev else "")
        env["LIBRARY_PATH"] = os.path.join(host, "lib")
    subprocess.run(cmd, check=True, env=env)


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit("usage: kanso-live-kernel.py KERNEL_TREE LIVE_BZIMAGE [USB_BZIMAGE]")
    tree = sys.argv[1]
    live_out = sys.argv[2]
    usb_out = sys.argv[3] if len(sys.argv) == 4 else ""
    built = os.path.join(tree, "arch/x86/boot/bzImage")
    hits = find_hits(tree)
    new = live_bytes()
    restored = False
    built_live = False
    try:
        write_at(hits, new)
        for path, _off in hits:
            os.utime(path, None)
        make_bzimage(tree)
        built_live = True
        shutil.copyfile(built, live_out)
        write_at(hits, OLD)
        restored = True
        for path, _off in hits:
            os.utime(path, None)
        make_bzimage(tree)
        if usb_out:
            shutil.copyfile(built, usb_out)
    finally:
        if not restored:
            try:
                write_at(hits, OLD)
                for path, _off in hits:
                    os.utime(path, None)
                # The first link replaced bzImage. Put the USB line back.
                if built_live:
                    make_bzimage(tree)
            except Exception as exc:
                sys.stderr.write("kanso-live-kernel: restore failed: %s\n" % exc)


if __name__ == "__main__":
    main()
