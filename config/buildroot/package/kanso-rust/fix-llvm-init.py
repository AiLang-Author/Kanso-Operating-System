#!/usr/bin/env python3
"""Align Rust's BOLTed libLLVM so the loader executes .text.

llvm-bolt writes the new .text, .text.cold, .eh_frame and .rodata at
their section file offsets, and points DT_INIT, symbols and
relocations at those virtual addresses. The executable PT_LOAD that
covers those addresses maps a file offset 0x5418 bytes later, so the
loader runs the wrong bytes and rustc SIGSEGVs in DT_INIT before main.
The shift is not a page multiple, so the program header cannot be
corrected and still be mmap-congruent. Copy each shifted PROGBITS
section onto the file offset the segment actually maps.

A second run sees that the start of the section already matches the
mapped bytes and leaves the file alone. The first 0x5418 bytes of the
section are not overwritten, which is what makes that check true.
"""
import os
import struct
import sys

PT_LOAD = 1
PF_X = 1
SHT_PROGBITS = 1
HEAD = 16


def phdrs(data):
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    out = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, _pp, p_filesz, _pm, _pa = struct.unpack_from(
            "<IIQQQQQQ", data, off
        )
        out.append((p_type, p_flags, p_offset, p_vaddr, p_filesz))
    return out


def shdrs(data):
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 58)
    hdrs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        hdrs.append(struct.unpack_from("<IIQQQQIIQQ", data, off))
    str_off, str_size = hdrs[e_shstrndx][4], hdrs[e_shstrndx][5]
    names = data[str_off : str_off + str_size]
    return hdrs, names


def sname(names, sh):
    return names[sh[0] :].split(b"\0", 1)[0].decode()


def covering_load(phdr, va):
    for p_type, p_flags, p_offset, p_vaddr, p_filesz in phdr:
        if p_type == PT_LOAD and p_vaddr <= va < p_vaddr + p_filesz:
            return p_flags, p_offset + (va - p_vaddr), p_filesz - (va - p_vaddr)
    return None, None, None


def patch(path):
    with open(path, "r+b") as f:
        data = f.read()
        if data[:4] != b"\x7fELF" or data[4] != 2:
            # 1.90 ships a GNU ld script named libLLVM-*-rust-*.so next to
            # the real libLLVM.so.*-rust-* library. Skip it.
            print(f"skip non-ELF {path}")
            return 0
        phdr = phdrs(data)
        hdrs, names = shdrs(data)
        moved = []
        deltas = set()
        for sh in hdrs:
            if sh[1] != SHT_PROGBITS or sh[3] == 0 or sh[5] == 0:
                continue
            flags, mapped, fit = covering_load(phdr, sh[3])
            if mapped is None or not (flags & PF_X):
                continue
            delta = mapped - sh[4]
            if delta == 0:
                continue
            if delta < 0:
                print(f"refuse negative delta {delta:#x} for {sname(names, sh)} {path}")
                return 1
            n = min(sh[5], fit)
            moved.append((sname(names, sh), sh[4], n, delta))
            deltas.add(delta)
        if not moved:
            print(f"no bolted shift {path}")
            return 0
        if len(deltas) != 1:
            print(f"mixed deltas {sorted(deltas)} {path}")
            return 1
        delta = deltas.pop()
        name0, off0, _n0, _d0 = moved[0]
        if data[off0 : off0 + HEAD] == data[off0 + delta : off0 + delta + HEAD]:
            print(f"already aligned ({name0} +{delta:#x}) {path}")
            return 0
        buf = bytearray(data)
        for name, off, n, delta in moved:
            buf[off + delta : off + delta + n] = data[off : off + n]
            print(f"aligned {name} {n:#x} bytes +{delta:#x}")
        f.seek(0)
        f.write(buf)
        f.flush()
        print(f"patched {path}")
        return 0


def main(argv):
    roots = argv[1:] or ["/usr/lib"]
    status = 0
    seen = set()
    for root in roots:
        paths = [root] if os.path.isfile(root) else []
        if not paths:
            for dirpath, _dirs, files in os.walk(root):
                for name in files:
                    # 1.74: libLLVM-17-rust-1.74.1-stable.so
                    # 1.90: libLLVM.so.20.1-rust-1.90.0-stable
                    if "libLLVM" in name and "rust" in name:
                        paths.append(os.path.join(dirpath, name))
        for path in paths:
            st = os.stat(path)
            key = (st.st_dev, st.st_ino)
            if key in seen:
                continue
            seen.add(key)
            status = max(status, patch(path))
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv))
