#!/usr/bin/env python3
"""Refuse a Kanso image that is not safe to publish.

Reads a GPT disk image or a hybrid ISO without mounting it and without
copying the root partition out. Boot files are the kernels, the EFI stub,
and the GRUB configs. The root is only the password, the SSH key, Dropbear,
and image-kind.

An empty root password is a warning until src/kanso/init/ShaCrypt.ailang
exists, and a failure after that. "!" and a "$5$" hash pass.
"""
import gzip
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

NEEDLE = b"kanso.dev"
LINUX_GUID = bytes.fromhex("AF3DC60F838472478E793D69D8477DE4")
EFI_GUID = bytes.fromhex("28732AC11FF8D211BA4B00A0C93EC93B")
BIOS_GUID = bytes.fromhex("4861682149646F6E744E656564454649")

EXT4_EXTENTS_FL = 0x00080000
EXT4_INDEX_FL = 0x00001000
EXT4_INCOMPAT_FILETYPE = 0x2
EXT4_INCOMPAT_64BIT = 0x80
EXT4_EXT_MAGIC = 0xF30A


def u16(b, o):
    return b[o] | (b[o + 1] << 8)


def u32(b, o):
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)


def u64(b, o):
    return u32(b, o) | (u32(b, o + 4) << 32)


def repo_root():
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def shacrypt_landed():
    return os.path.isfile(os.path.join(repo_root(), "src", "kanso", "init", "ShaCrypt.ailang"))


class Ext4(object):
    """Just enough ext4 to read a path. Extents, htree, and 64-bit descriptors."""

    def __init__(self, path, base):
        self.f = open(path, "rb")
        self.base = base
        self.f.seek(base + 1024)
        sb = self.f.read(1024)
        if len(sb) < 256 or u16(sb, 56) != 0xEF53:
            raise ValueError("not an ext filesystem at offset %d" % base)
        self.block_size = 1024 << u32(sb, 24)
        self.inodes_per_group = u32(sb, 40)
        self.first_data_block = u32(sb, 20)
        self.inode_size = u16(sb, 88)
        incompat = u32(sb, 96)
        self.filetype = bool(incompat & EXT4_INCOMPAT_FILETYPE)
        if incompat & EXT4_INCOMPAT_64BIT:
            self.desc_size = u16(sb, 254) or 64
        else:
            self.desc_size = 32
        self.desc_table = (self.first_data_block + 1) * self.block_size
        if self.inode_size < 128 or self.block_size < 1024:
            raise ValueError("unexpected ext geometry")

    def close(self):
        self.f.close()

    def read_at(self, off, n):
        self.f.seek(self.base + off)
        data = self.f.read(n)
        if len(data) < n:
            data = data + b"\x00" * (n - len(data))
        return data

    def read_phys(self, block):
        return self.read_at(block * self.block_size, self.block_size)

    def inode_table(self, group):
        desc = self.read_at(self.desc_table + group * self.desc_size, self.desc_size)
        lo = u32(desc, 8)
        hi = u32(desc, 40) if self.desc_size >= 64 else 0
        return (hi << 32) | lo

    def read_inode(self, ino):
        group = (ino - 1) // self.inodes_per_group
        index = (ino - 1) % self.inodes_per_group
        table = self.inode_table(group)
        off = table * self.block_size + index * self.inode_size
        return self.read_at(off, self.inode_size)

    def isize(self, raw):
        size = u32(raw, 4)
        if self.inode_size >= 112:
            size |= u32(raw, 108) << 32
        return size

    def map_block(self, raw, logical):
        flags = u32(raw, 32)
        if not (flags & EXT4_EXTENTS_FL):
            if self.isize(raw) == 0:
                return None
            raise ValueError("inode has no extents")
        return self._map_extent(raw[40:100], logical)

    def _map_extent(self, buf, logical):
        if len(buf) < 12 or u16(buf, 0) != EXT4_EXT_MAGIC:
            return None
        entries = u16(buf, 2)
        depth = u16(buf, 6)
        if entries > 340:
            return None
        if depth == 0:
            for i in range(entries):
                off = 12 + i * 12
                if off + 12 > len(buf):
                    return None
                ee_block = u32(buf, off)
                ee_len = u16(buf, off + 4) & 0x7FFF
                start = (u16(buf, off + 6) << 32) | u32(buf, off + 8)
                if ee_len and ee_block <= logical < ee_block + ee_len:
                    return start + (logical - ee_block)
            return None
        chosen = None
        for i in range(entries):
            off = 12 + i * 12
            if off + 12 > len(buf):
                return None
            ei_block = u32(buf, off)
            if ei_block <= logical:
                chosen = off
        if chosen is None:
            return None
        phys = (u16(buf, chosen + 8) << 32) | u32(buf, chosen + 4)
        child = self.read_phys(phys)
        return self._map_extent(child, logical)

    def read_logical(self, raw, logical):
        phys = self.map_block(raw, logical)
        if phys is None:
            return b"\x00" * self.block_size
        return self.read_phys(phys)

    def read_bytes(self, raw, size, limit):
        if size > limit:
            size = limit
        out = bytearray()
        logical = 0
        while len(out) < size:
            blk = self.read_logical(raw, logical)
            need = size - len(out)
            out += blk[:need]
            logical += 1
            if logical > 1024:
                break
        return bytes(out)

    def symlink_target(self, raw):
        size = self.isize(raw)
        flags = u32(raw, 32)
        if size < 60 and not (flags & EXT4_EXTENTS_FL):
            return raw[40:40 + size]
        return self.read_bytes(raw, size, 4096)

    def iter_dirents(self, data):
        off = 0
        n = len(data)
        while off + 8 <= n:
            ino = u32(data, off)
            rec = u16(data, off + 4)
            if rec < 8 or off + rec > n:
                break
            if self.filetype:
                name_len = data[off + 6]
            else:
                name_len = u16(data, off + 6)
            if ino and name_len and 8 + name_len <= rec:
                yield data[off + 8:off + 8 + name_len], ino
            off += rec

    def dir_leaves(self, raw):
        flags = u32(raw, 32)
        blocks = self.isize(raw) // self.block_size
        if not (flags & EXT4_INDEX_FL) or blocks == 0:
            return list(range(blocks))
        try:
            return self._htree_leaves(raw)
        except ValueError:
            return list(range(blocks))

    def _htree_leaves(self, raw):
        root = self.read_logical(raw, 0)
        info_len = root[29]
        levels = root[30]
        if info_len != 8 or levels > 2:
            raise ValueError("unexpected htree")
        return self._walk_dx(raw, root, 24 + info_len, levels)

    def _walk_dx(self, raw, data, entries_off, levels):
        count = u16(data, entries_off + 2)
        if count < 1 or entries_off + count * 8 > len(data):
            raise ValueError("bad dx count")
        blocks = []
        for i in range(count):
            blocks.append(u32(data, entries_off + i * 8 + 4))
        if levels == 0:
            return blocks
        leaves = []
        for block in blocks:
            child = self.read_logical(raw, block)
            leaves.extend(self._walk_dx(raw, child, 8, levels - 1))
        return leaves

    def dir_lookup(self, raw, name):
        want = name.encode() if isinstance(name, str) else name
        for logical in self.dir_leaves(raw):
            data = self.read_logical(raw, logical)
            for got, ino in self.iter_dirents(data):
                if got == want:
                    return ino
        return None

    def walk(self, path):
        ino = 2
        raw = self.read_inode(ino)
        hops = 0
        parts = [p for p in path.split("/") if p and p != "."]
        i = 0
        while i < len(parts):
            mode = u16(raw, 0) & 0xF000
            if mode == 0xA000:
                if hops >= 8:
                    return None
                hops += 1
                target = self.symlink_target(raw).decode("utf-8", "replace")
                if target.startswith("/"):
                    parts = [p for p in target.split("/") if p] + parts[i:]
                    ino = 2
                    raw = self.read_inode(ino)
                    i = 0
                else:
                    extra = [p for p in target.split("/") if p]
                    parts = parts[:i] + extra + parts[i:]
                continue
            if mode != 0x4000:
                return None
            child = self.dir_lookup(raw, parts[i])
            if child is None:
                return None
            ino = child
            raw = self.read_inode(ino)
            i += 1
        hops = 0
        while (u16(raw, 0) & 0xF000) == 0xA000 and hops < 8:
            hops += 1
            target = self.symlink_target(raw).decode("utf-8", "replace")
            nxt = self.walk(target if target.startswith("/") else path)
            if nxt is None:
                return None
            ino, raw = nxt
            break
        return ino, raw

    def read_text_file(self, path, limit=1024 * 1024):
        found = self.walk(path)
        if found is None:
            return None
        _ino, raw = found
        if (u16(raw, 0) & 0xF000) != 0x8000:
            return None
        return self.read_bytes(raw, self.isize(raw), limit)

    def list_dir(self, path):
        found = self.walk(path)
        if found is None:
            return None
        _ino, raw = found
        if (u16(raw, 0) & 0xF000) != 0x4000:
            return None
        out = []
        for logical in self.dir_leaves(raw):
            data = self.read_logical(raw, logical)
            for name, ino in self.iter_dirents(data):
                if name in (b".", b".."):
                    continue
                child = self.read_inode(ino)
                mode = u16(child, 0) & 0xF000
                out.append((name.decode("utf-8", "replace"), self.isize(child), mode == 0x8000))
        return out

    def list_typed(self, path):
        """(name, type nibble) for each child. 0x4000 dir, 0x8000 file, 0xA000 symlink."""
        found = self.walk(path)
        if found is None:
            return None
        _ino, raw = found
        if (u16(raw, 0) & 0xF000) != 0x4000:
            return None
        out = []
        for logical in self.dir_leaves(raw):
            data = self.read_logical(raw, logical)
            for name, ino in self.iter_dirents(data):
                if name in (b".", b".."):
                    continue
                child = self.read_inode(ino)
                mode = u16(child, 0) & 0xF000
                out.append((name.decode("utf-8", "replace"), mode))
        return out


class Fat(object):
    def __init__(self, path, base):
        self.f = open(path, "rb")
        self.base = base
        self.f.seek(base)
        boot = self.f.read(512)
        if len(boot) < 512 or boot[510:512] != b"\x55\xaa":
            raise ValueError("not a FAT boot sector")
        self.bps = u16(boot, 11)
        self.spc = boot[13]
        self.reserved = u16(boot, 14)
        self.num_fats = boot[16]
        self.root_entries = u16(boot, 17)
        fat16 = u16(boot, 22)
        total16 = u16(boot, 19)
        total32 = u32(boot, 32)
        self.total = total16 or total32
        self.fat_sectors = fat16 or u32(boot, 36)
        self.root_sectors = ((self.root_entries * 32) + (self.bps - 1)) // self.bps
        self.data_sec = self.reserved + self.num_fats * self.fat_sectors + self.root_sectors
        clusters = (self.total - self.data_sec) // self.spc
        if self.root_entries == 0:
            self.bits = 32
            self.root_cluster = u32(boot, 44)
        elif clusters < 4085:
            self.bits = 12
            self.root_cluster = 0
        else:
            self.bits = 16
            self.root_cluster = 0
        fat_bytes = self.fat_sectors * self.bps
        self.f.seek(base + self.reserved * self.bps)
        self.fat = self.f.read(fat_bytes)
        self.cluster_bytes = self.spc * self.bps

    def close(self):
        self.f.close()

    def next_cluster(self, cluster):
        if self.bits == 32:
            v = u32(self.fat, cluster * 4) & 0x0FFFFFFF
            return None if v >= 0x0FFFFFF8 or v == 0 else v
        if self.bits == 16:
            v = u16(self.fat, cluster * 2)
            return None if v >= 0xFFF8 or v == 0 else v
        off = cluster + (cluster // 2)
        if off + 2 > len(self.fat):
            return None
        v = u16(self.fat, off)
        v = (v >> 4) if (cluster & 1) else (v & 0x0FFF)
        return None if v >= 0xFF8 or v == 0 else v

    def read_chain(self, cluster, size):
        out = bytearray()
        seen = set()
        while cluster and cluster >= 2 and len(out) < size:
            if cluster in seen or cluster > 0x0FFFFFF0:
                break
            seen.add(cluster)
            sec = self.data_sec + (cluster - 2) * self.spc
            self.f.seek(self.base + sec * self.bps)
            out += self.f.read(self.cluster_bytes)
            cluster = self.next_cluster(cluster)
            if len(seen) > 65536:
                break
        return bytes(out[:size])

    def read_root(self):
        if self.bits == 32:
            return self.read_chain(self.root_cluster, 4 * 1024 * 1024)
        self.f.seek(self.base + (self.reserved + self.num_fats * self.fat_sectors) * self.bps)
        return self.f.read(self.root_sectors * self.bps)

    def iter_entries(self, data):
        off = 0
        while off + 32 <= len(data):
            ent = data[off:off + 32]
            off += 32
            if ent[0] == 0x00:
                break
            if ent[0] == 0xE5 or ent[11] == 0x0F or (ent[11] & 0x08):
                continue
            name = ent[0:8].decode("latin1").rstrip(" ")
            ext = ent[8:11].decode("latin1").rstrip(" ")
            if name[:1] == "\x05":
                name = "\xe5" + name[1:]
            text = name + (("." + ext) if ext else "")
            cluster = (u16(ent, 20) << 16) | u16(ent, 26)
            size = u32(ent, 28)
            is_dir = bool(ent[11] & 0x10)
            yield text, cluster, size, is_dir

    def walk(self):
        """Return (path, bytes) for every file, capped at 80 MiB each."""
        found = []

        def rec(prefix, data, depth):
            if depth > 8:
                return
            for name, cluster, size, is_dir in self.iter_entries(data):
                path = prefix + name
                if is_dir:
                    if cluster < 2:
                        continue
                    rec(path + "/", self.read_chain(cluster, 1024 * 1024), depth + 1)
                else:
                    cap = min(size, 80 * 1024 * 1024)
                    blob = self.read_chain(cluster, cap) if cluster >= 2 else b""
                    found.append((path, blob))

        rec("", self.read_root(), 0)
        return found


def parse_gpt(path):
    f = open(path, "rb")
    f.seek(512)
    hdr = f.read(92)
    if hdr[0:8] != b"EFI PART":
        f.close()
        raise ValueError("no GPT header")
    entry_lba = u64(hdr, 72)
    count = u32(hdr, 80)
    esize = u32(hdr, 84)
    if esize < 128 or count > 1024:
        f.close()
        raise ValueError("bad GPT entries")
    f.seek(entry_lba * 512)
    raw = f.read(count * esize)
    parts = []
    for i in range(count):
        ent = raw[i * esize:(i + 1) * esize]
        if len(ent) < 128 or ent[0:16] == b"\x00" * 16:
            continue
        start = u64(ent, 32)
        end = u64(ent, 40)
        parts.append({"type": ent[0:16], "start": start * 512, "end": (end + 1) * 512})
    return f, parts


def gzip_payloads(data):
    start = 0
    tries = 0
    while tries < 32:
        i = data.find(b"\x1f\x8b\x08", start)
        if i < 0:
            break
        start = i + 1
        tries += 1
        try:
            out = zlib.decompressobj(16 + zlib.MAX_WBITS).decompress(
                data[i:], 160 * 1024 * 1024)
        except Exception:
            continue
        if len(out) >= 16:
            yield out


def scan_boot(name, data, problems):
    if NEEDLE in data:
        problems.append("%s contains kanso.dev" % name)
        return
    for payload in gzip_payloads(data):
        if NEEDLE in payload:
            problems.append("%s gzip payload contains kanso.dev" % name)
            return


def root_password_field(text):
    if text is None:
        return None
    for line in text.splitlines():
        if line.startswith("root:"):
            parts = line.split(":")
            if len(parts) < 2:
                return None
            return parts[1]
    return None


# Account state does not belong in an image. config.toml is a common
# name and is not on this list.
_CRED_DIRS = (".grok", ".claude")
_CRED_FILES = (".credentials.json", "auth.json")
_CRED_DEPTH = 32


def credential_problems(ext):
    problems = []

    def visit(path, depth):
        entries = ext.list_typed(path)
        if entries is None:
            if path == "/":
                problems.append("cannot list / for account folders")
            return
        for name, mode in entries:
            shown = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
            if name in _CRED_DIRS and mode in (0x4000, 0xA000):
                problems.append("%s is an account folder" % shown)
            if name in _CRED_FILES and mode == 0x8000:
                problems.append("%s is an account credential" % shown)
            if mode != 0x4000:
                continue
            if depth >= _CRED_DEPTH:
                problems.append("credential walk stopped at %s" % shown)
            else:
                visit(shown, depth + 1)

    visit("/", 0)
    return problems


def squash_credential_problems(listing):
    """listing is unsquashfs -ll text. A symlink named .grok or .claude counts."""
    problems = []
    if listing is None:
        return ["unsquashfs did not list the live root"]
    for line in listing.splitlines():
        if "squashfs-root" not in line:
            continue
        path = line.split("squashfs-root", 1)[1]
        path = path.split(" -> ", 1)[0].strip()
        if not path.startswith("/"):
            continue
        base = path.rsplit("/", 1)[-1]
        kind = line[:1]
        shown = path
        if base in _CRED_DIRS and kind in ("d", "l"):
            problems.append("%s is an account folder" % shown)
        if base in _CRED_FILES and kind == "-":
            problems.append("%s is an account credential" % shown)
    return problems


def collect_root_problems(kind_text, shadow_text, auth_text, dropbear, expect_kind, landed):
    """dropbear is a list of (name, size, is_regular) or None if the dir is missing."""
    problems = []
    warnings = []
    got = "" if kind_text is None else kind_text.strip()
    if got != expect_kind:
        problems.append("image-kind is %r, wanted %s" % (got, expect_kind))
    field = root_password_field(shadow_text)
    if field is None:
        problems.append("shadow has no root line")
    elif field == "":
        msg = "root password is empty"
        if landed:
            problems.append(msg)
        else:
            warnings.append(
                msg + "; password hashing is not in the tree yet, so the owner decides")
    auth = "" if auth_text is None else auth_text.strip()
    if auth:
        problems.append("/root/.ssh/authorized_keys is not empty")
    if dropbear:
        for name, size, is_reg in dropbear:
            if is_reg and size > 0:
                problems.append("/etc/dropbear/%s is a host key" % name)
    return problems, warnings


def check_ext4(path, base, expect_kind, landed):
    ext = Ext4(path, base)
    try:
        kind = ext.read_text_file("/etc/kanso/image-kind")
        shadow = ext.read_text_file("/etc/shadow")
        auth = ext.read_text_file("/root/.ssh/authorized_keys")
        listed = ext.list_dir("/etc/dropbear")
        kind_s = None if kind is None else kind.decode("utf-8", "replace")
        shadow_s = None if shadow is None else shadow.decode("utf-8", "replace")
        auth_s = None if auth is None else auth.decode("utf-8", "replace")
        problems, warnings = collect_root_problems(
            kind_s, shadow_s, auth_s, listed, expect_kind, landed)
        problems.extend(credential_problems(ext))
        return problems, warnings
    finally:
        ext.close()


def check_squashfs(path, expect_kind, landed):
    def cat(rel):
        r = subprocess.run(
            ["unsquashfs", "-cat", path, rel],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if r.returncode != 0:
            return None
        return r.stdout.decode("utf-8", "replace")

    def listing(rel):
        r = subprocess.run(
            ["unsquashfs", "-ll", path, rel],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if r.returncode != 0:
            return None
        out = []
        for line in r.stdout.decode("utf-8", "replace").splitlines():
            parts = line.split()
            if len(parts) < 5 or parts[0].startswith("d"):
                continue
            # mode links owner size date time name...
            # squashfs-tools: mode owner size date time path
            try:
                size = int(parts[2])
            except ValueError:
                continue
            name = parts[-1]
            base = name.rsplit("/", 1)[-1]
            if base in (rel, rel.rstrip("/"), "."):
                continue
            out.append((base, size, parts[0].startswith("-")))
        return out

    problems, warnings = collect_root_problems(
        cat("/etc/kanso/image-kind"),
        cat("/etc/shadow"),
        cat("/root/.ssh/authorized_keys"),
        listing("/etc/dropbear"),
        expect_kind,
        landed,
    )
    listed = subprocess.run(
        ["unsquashfs", "-ll", path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    text = listed.stdout.decode("utf-8", "replace") if listed.returncode == 0 else None
    problems.extend(squash_credential_problems(text))
    return problems, warnings


def boot_names(path):
    low = path.lower()
    base = low.rsplit("/", 1)[-1]
    return base in (
        "bzimage", "vmlinuz", "bootx64.efi", "initrd", "grub.cfg",
        "grub-eltorito.img", "core.img",
    ) or base.endswith(".efi")


def check_img(path, landed):
    problems = []
    warnings = []
    f, parts = parse_gpt(path)
    try:
        saw_root = False
        for part in parts:
            if part["type"] == LINUX_GUID:
                saw_root = True
                p, w = check_ext4(path, part["start"], "usb", landed)
                problems.extend(p)
                warnings.extend(w)
            elif part["type"] == EFI_GUID:
                try:
                    fat = Fat(path, part["start"])
                except ValueError as exc:
                    problems.append("ESP: %s" % exc)
                    continue
                try:
                    for name, blob in fat.walk():
                        if boot_names(name):
                            scan_boot(name, blob, problems)
                finally:
                    fat.close()
            elif part["type"] == BIOS_GUID:
                f.seek(part["start"])
                blob = f.read(min(part["end"] - part["start"], 4 * 1024 * 1024))
                scan_boot("BIOS boot partition", blob, problems)
        if not saw_root:
            problems.append("GPT has no Linux root partition")
    finally:
        f.close()
    return problems, warnings


def xorriso_bin():
    for cand in ("xorriso",):
        path = shutil.which(cand)
        if path:
            return path
    homes = []
    host = os.environ.get("HOST_DIR", "")
    if host:
        homes.append(host)
    out = os.environ.get("KANSO_BR_OUT", "")
    if out:
        homes.append(os.path.join(out, "host"))
    home = os.environ.get("HOME", "")
    if home:
        homes.append(os.path.join(home, "kanso-br", "host"))
    for host in homes:
        cand = os.path.join(host, "bin", "xorriso")
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def iso_esp_offset(path):
    """Byte offset of the EFI system partition (MBR type 0xef), or None."""
    with open(path, "rb") as fh:
        mbr = fh.read(512)
    if len(mbr) < 512 or mbr[510:512] != b"\x55\xaa":
        return None
    for i in range(4):
        entry = mbr[446 + 16 * i:462 + 16 * i]
        if entry[4] == 0xef:
            return struct.unpack("<I", entry[8:12])[0] * 512
    return None


def check_iso(path, landed):
    tool = xorriso_bin()
    if tool is None:
        return ["xorriso is not installed; cannot read the ISO"], []
    work = tempfile.mkdtemp(prefix="kanso-rel-")
    problems = []
    warnings = []
    try:
        wanted = [
            "live/root.squashfs",
            "live/bzImage",
            "live/vmlinuz",
            "live/initrd",
            "boot/grub/grub.cfg",
            "boot/grub/grub-eltorito.img",
            "boot/efi.img",
        ]
        for rel in wanted:
            dest = os.path.join(work, rel)
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            subprocess.run(
                [tool, "-osirrox", "on", "-indev", path, "-extract", rel, dest],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        sq = os.path.join(work, "live/root.squashfs")
        if not os.path.isfile(sq) or os.path.getsize(sq) == 0:
            problems.append("ISO has no live/root.squashfs")
        else:
            p, w = check_squashfs(sq, "live", landed)
            problems.extend(p)
            warnings.extend(w)
        for rel in ("live/bzImage", "live/vmlinuz", "live/initrd",
                    "boot/grub/grub.cfg", "boot/grub/grub-eltorito.img"):
            dest = os.path.join(work, rel)
            if os.path.isfile(dest) and os.path.getsize(dest) > 0:
                with open(dest, "rb") as fh:
                    scan_boot(rel, fh.read(), problems)
        efi = os.path.join(work, "boot/efi.img")
        efi_offset = 0
        if not os.path.isfile(efi):
            # The EFI image is the ISO's appended EFI system partition.
            efi = path
            efi_offset = iso_esp_offset(path)
        if efi_offset is None:
            problems.append("ISO has no EFI system partition")
        else:
            try:
                fat = Fat(efi, efi_offset)
            except ValueError as exc:
                problems.append("EFI system partition: %s" % exc)
            else:
                try:
                    for name, blob in fat.walk():
                        if boot_names(name):
                            scan_boot("efi.img:" + name, blob, problems)
                finally:
                    fat.close()
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return problems, warnings


def detect(path):
    ext = os.path.splitext(path)[1].lower()
    if ext == ".iso":
        return "iso"
    if ext == ".img":
        return "img"
    with open(path, "rb") as f:
        f.seek(32768)
        mag = f.read(6)
        if len(mag) >= 6 and mag[0:1] == b"\x01" and mag[1:6] == b"CD001":
            return "iso"
        f.seek(512)
        if f.read(8) == b"EFI PART":
            return "img"
    return None


def check_image(path, landed=None):
    if landed is None:
        landed = shacrypt_landed()
    kind = detect(path)
    if kind == "iso":
        return check_iso(path, landed)
    if kind == "img":
        return check_img(path, landed)
    return ["not a GPT disk image or an ISO: %s" % path], []


def report(path, problems, warnings):
    for w in warnings:
        sys.stderr.write("kanso-release-check: warning: %s\n" % w)
    if problems:
        for p in problems:
            sys.stderr.write("kanso-release-check: %s\n" % p)
        sys.stderr.write("kanso-release-check: refused %s\n" % path)
        return 1
    sys.stderr.write("kanso-release-check: pass %s\n" % path)
    return 0


def _run(cmd):
    subprocess.check_call(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def _debugfs(image, commands):
    path = image + ".cmds"
    with open(path, "w") as fh:
        fh.write("\n".join(commands) + "\n")
    subprocess.check_call(
        ["debugfs", "-w", "-f", path, image],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def _write(path, text):
    with open(path, "w") as fh:
        fh.write(text)


def make_ext4(path, opts, kind, shadow, keys, hostkey):
    _run(["mkfs.ext4", "-q", "-F", "-L", "rootfs", "-O", opts, path, "16M"])
    d = path + ".d"
    os.makedirs(d, exist_ok=True)
    _write(os.path.join(d, "kind"), kind + "\n")
    _write(os.path.join(d, "shadow"), "root:%s:19000:0:99999:7:::\n" % shadow)
    _write(os.path.join(d, "keys"), keys if keys else "\n")
    cmds = [
        "mkdir /etc",
        "mkdir /etc/kanso",
        "mkdir /root",
        "mkdir /root/.ssh",
        "mkdir /etc/dropbear",
        "write %s /etc/kanso/image-kind" % os.path.join(d, "kind"),
        "write %s /etc/shadow" % os.path.join(d, "shadow"),
        "write %s /root/.ssh/authorized_keys" % os.path.join(d, "keys"),
    ]
    if hostkey is not None:
        _write(os.path.join(d, "hostkey"), hostkey)
        cmds.append("write %s /etc/dropbear/dropbear_ed25519_host_key" % os.path.join(d, "hostkey"))
    _debugfs(path, cmds)


def kernel_blob(bad):
    payload = b"console=tty0 rootwait amdgpu.cik_support=1\n" + (b"pad " * 400)
    if bad:
        payload += b" kanso.dev "
    return b"stub console=tty0\x00" + gzip.compress(payload)


def make_fat(path, blob, bits=16):
    # Sizes are KiB. 8 MiB is FAT16. 64 MiB is large enough for FAT32.
    size = "16384" if bits == 16 else "65536"
    _run(["mkfs.vfat", "-F", str(bits), "-C", path, size])
    os.environ["MTOOLS_SKIP_CHECK"] = "1"
    subprocess.check_call(
        ["mmd", "-i", path, "::/EFI", "::/EFI/BOOT"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    src = path + ".efi"
    with open(src, "wb") as fh:
        fh.write(blob)
    subprocess.check_call(
        ["mcopy", "-i", path, src, "::/EFI/BOOT/BOOTX64.EFI"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def gpt_image(path, parts):
    """parts: list of (type guid, blob). Starts at 1 MiB, primary GPT only."""
    sector = 512
    align = 2048
    cursor = align
    laid = []
    for guid, blob in parts:
        nsec = max(1, (len(blob) + sector - 1) // sector)
        start = cursor
        end = start + nsec - 1
        laid.append((guid, start, end, blob))
        cursor = ((end + 1) + align - 1) // align * align
    total = cursor + 64
    data = bytearray(total * sector)
    data[510] = 0x55
    data[511] = 0xAA
    hdr = bytearray(92)
    hdr[0:8] = b"EFI PART"
    struct.pack_into("<I", hdr, 8, 0x00010000)
    struct.pack_into("<I", hdr, 12, 92)
    struct.pack_into("<Q", hdr, 24, 1)
    struct.pack_into("<Q", hdr, 72, 2)
    struct.pack_into("<I", hdr, 80, 128)
    struct.pack_into("<I", hdr, 84, 128)
    ent = bytearray(128 * 128)
    for i, (guid, start, end, blob) in enumerate(laid):
        off = i * 128
        ent[off:off + 16] = guid
        ent[off + 16:off + 32] = os.urandom(16)
        struct.pack_into("<Q", ent, off + 32, start)
        struct.pack_into("<Q", ent, off + 40, end)
        data[start * sector:start * sector + len(blob)] = blob
    struct.pack_into("<I", hdr, 88, zlib.crc32(ent) & 0xFFFFFFFF)
    struct.pack_into("<I", hdr, 16, zlib.crc32(hdr) & 0xFFFFFFFF)
    data[512:512 + 92] = hdr
    data[1024:1024 + len(ent)] = ent
    with open(path, "wb") as fh:
        fh.write(data)


def self_test():
    fails = []

    def expect(cond, msg):
        if not cond:
            fails.append(msg)
            sys.stderr.write("self-test FAIL: %s\n" % msg)
        else:
            sys.stderr.write("self-test ok: %s\n" % msg)

    real = os.path.expanduser("~/kanso-br/images/rootfs.ext2")
    if os.path.isfile(real):
        ext = Ext4(real, 0)
        try:
            for rel in ("/etc/passwd", "/etc/shadow", "/root/.ssh/authorized_keys"):
                got = ext.read_text_file(rel)
                want = subprocess.check_output(
                    ["debugfs", "-R", "cat %s" % rel, real], stderr=subprocess.DEVNULL)
                expect(got == want, "reader matches debugfs %s (%s bytes)" % (rel, len(want)))
        finally:
            ext.close()

    tmp = tempfile.mkdtemp(prefix="kanso-rel-test-")
    try:
        for opts, label in (("^64bit", "32-bit descriptors"), ("64bit", "64-bit descriptors")):
            fs = os.path.join(tmp, label.replace(" ", "") + ".ext4")
            make_ext4(fs, opts, "usb", "!", "", None)
            ext = Ext4(fs, 0)
            try:
                kind = ext.read_text_file("/etc/kanso/image-kind")
                shadow = ext.read_text_file("/etc/shadow")
                expect(kind == b"usb\n", "%s image-kind" % label)
                expect(shadow is not None and shadow.startswith(b"root:!"), "%s shadow" % label)
                listed = ext.list_dir("/etc/dropbear")
                expect(listed == [], "%s empty dropbear" % label)
            finally:
                ext.close()

        blob = kernel_blob(False)
        fat = os.path.join(tmp, "efi.img")
        make_fat(fat, blob)
        fs = Fat(fat, 0)
        try:
            files = dict(fs.walk())
            got = None
            for name, data in files.items():
                if name.upper().endswith("BOOTX64.EFI"):
                    got = data
            expect(got == blob, "FAT16 round trip (%s)" % (None if got is None else len(got)))
        finally:
            fs.close()

        fat32 = os.path.join(tmp, "efi32.img")
        make_fat(fat32, blob, 32)
        fs = Fat(fat32, 0)
        try:
            got = None
            for name, data in fs.walk():
                if name.upper().endswith("BOOTX64.EFI"):
                    got = data
            expect(got == blob, "FAT32 round trip")
        finally:
            fs.close()

        ext_path = os.path.join(tmp, "root.ext4")
        make_ext4(ext_path, "^64bit", "usb", "!", "", None)
        with open(ext_path, "rb") as fh:
            root_blob = fh.read()
        bios = b"linux /bzImage console=tty0\nboot\n"
        bios = bios + b"\x00" * (1024 * 1024 - len(bios))
        with open(fat, "rb") as fh:
            fat_blob = fh.read()
        img = os.path.join(tmp, "good.img")
        gpt_image(img, [(BIOS_GUID, bios), (EFI_GUID, fat_blob), (LINUX_GUID, root_blob)])
        problems, warnings = check_image(img, landed=False)
        expect(problems == [] and warnings == [], "keyless image passes (%s)" % problems)

        bad_fat = os.path.join(tmp, "badefi.img")
        make_fat(bad_fat, kernel_blob(True))
        with open(bad_fat, "rb") as fh:
            bad_blob = fh.read()
        bad = os.path.join(tmp, "devcmd.img")
        gpt_image(bad, [(EFI_GUID, bad_blob), (LINUX_GUID, root_blob)])
        problems, _warnings = check_image(bad, landed=False)
        expect(any("kanso.dev" in p for p in problems), "kanso.dev is refused")

        keyed = os.path.join(tmp, "keyed.ext4")
        make_ext4(keyed, "^64bit", "usb", "!", "ssh-ed25519 AAAATEST\n", None)
        with open(keyed, "rb") as fh:
            keyed_blob = fh.read()
        kimg = os.path.join(tmp, "keyed.img")
        gpt_image(kimg, [(EFI_GUID, fat_blob), (LINUX_GUID, keyed_blob)])
        problems, _warnings = check_image(kimg, landed=False)
        expect(any("authorized_keys" in p for p in problems), "SSH key is refused")

        host = os.path.join(tmp, "host.ext4")
        make_ext4(host, "^64bit", "usb", "$5$rounds=1$salt$hash", "", "secret-host-key\n")
        with open(host, "rb") as fh:
            host_blob = fh.read()
        himg = os.path.join(tmp, "host.img")
        gpt_image(himg, [(EFI_GUID, fat_blob), (LINUX_GUID, host_blob)])
        problems, warnings = check_image(himg, landed=False)
        expect(any("host key" in p for p in problems), "Dropbear host key is refused")
        expect(warnings == [], "a $5$ password is not a warning")

        secret = os.path.join(tmp, "secret.ext4")
        make_ext4(secret, "^64bit", "usb", "!", "", None)
        auth_file = os.path.join(tmp, "auth.json")
        _write(auth_file, "{}\n")
        _debugfs(secret, [
            "mkdir /.claude",
            "symlink /.grok /etc",
            "write %s /auth.json" % auth_file,
        ])
        with open(secret, "rb") as fh:
            secret_blob = fh.read()
        simg = os.path.join(tmp, "secret.img")
        gpt_image(simg, [(EFI_GUID, fat_blob), (LINUX_GUID, secret_blob)])
        problems, _warnings = check_image(simg, landed=False)
        expect(any("/.claude" in p for p in problems), ".claude folder is refused")
        expect(any("/.grok" in p for p in problems), ".grok symlink is refused")
        expect(any("auth.json" in p for p in problems), "auth.json is refused")

        empty = os.path.join(tmp, "empty.ext4")
        make_ext4(empty, "^64bit", "usb", "", "", None)
        with open(empty, "rb") as fh:
            empty_blob = fh.read()
        eimg = os.path.join(tmp, "empty.img")
        gpt_image(eimg, [(EFI_GUID, fat_blob), (LINUX_GUID, empty_blob)])
        problems, warnings = check_image(eimg, landed=False)
        expect(problems == [] and any("empty" in w for w in warnings),
               "empty password warns until ShaCrypt")
        problems, _warnings = check_image(eimg, landed=True)
        expect(any("empty" in p for p in problems), "empty password fails once ShaCrypt exists")

        wrong = os.path.join(tmp, "livekind.ext4")
        make_ext4(wrong, "^64bit", "live", "!", "", None)
        with open(wrong, "rb") as fh:
            wrong_blob = fh.read()
        wimg = os.path.join(tmp, "livekind.img")
        gpt_image(wimg, [(EFI_GUID, fat_blob), (LINUX_GUID, wrong_blob)])
        problems, _warnings = check_image(wimg, landed=False)
        expect(any("image-kind" in p for p in problems), "live image-kind is refused on a disk image")

        sqdir = os.path.join(tmp, "sq")
        for rel in ("etc/kanso", "etc/dropbear", "root/.ssh"):
            os.makedirs(os.path.join(sqdir, rel))
        _write(os.path.join(sqdir, "etc/kanso/image-kind"), "live\n")
        _write(os.path.join(sqdir, "etc/shadow"), "root:!:19000:0:99999:7:::\n")
        _write(os.path.join(sqdir, "root/.ssh/authorized_keys"), "")
        sq = os.path.join(tmp, "root.squashfs")
        _run(["mksquashfs", sqdir, sq, "-comp", "gzip", "-noappend", "-no-progress"])
        problems, warnings = check_squashfs(sq, "live", False)
        expect(problems == [] and warnings == [], "squashfs live root passes")
        _write(os.path.join(sqdir, "etc/dropbear/dropbear_rsa_host_key"), "x\n")
        sq2 = os.path.join(tmp, "rooted.squashfs")
        _run(["mksquashfs", sqdir, sq2, "-comp", "gzip", "-noappend", "-no-progress"])
        problems, _warnings = check_squashfs(sq2, "live", False)
        expect(any("host key" in p for p in problems), "squashfs host key is refused")

        os.makedirs(os.path.join(sqdir, ".claude"))
        _write(os.path.join(sqdir, "home-auth.json"), "{}\n")
        # auth.json has to be a regular file; the name is the whole point.
        os.rename(os.path.join(sqdir, "home-auth.json"), os.path.join(sqdir, "auth.json"))
        sq3 = os.path.join(tmp, "secret.squashfs")
        _run(["mksquashfs", sqdir, sq3, "-comp", "gzip", "-noappend", "-no-progress"])
        problems, _warnings = check_squashfs(sq3, "live", False)
        expect(any(".claude" in p for p in problems), "squashfs .claude folder is refused")
        expect(any("auth.json" in p for p in problems), "squashfs auth.json is refused")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if fails:
        sys.stderr.write("kanso-release-check: self-test failed (%d)\n" % len(fails))
        return 1
    sys.stderr.write("kanso-release-check: self-test passed\n")
    return 0


def main(argv):
    if len(argv) == 2 and argv[1] == "--self-test":
        return self_test()
    if len(argv) != 2 or argv[1] in ("-h", "--help"):
        sys.stderr.write("usage: kanso-release-check.sh IMAGE\n")
        return 2
    path = argv[1]
    if not os.path.isfile(path):
        sys.stderr.write("kanso-release-check: no such file %s\n" % path)
        return 2
    problems, warnings = check_image(path)
    return report(path, problems, warnings)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
