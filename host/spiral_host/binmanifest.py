"""binary manifest (spmf) encoding, the form the on-device installer parses.

layout, all integers little endian:

  header   magic "SPMF", u32 version
  source   u64 ipsw_size, 20 bytes ipsw_sha1, u16 url_len, url
  member   u64 data_offset, u64 compressed_size, u64 size, u64 stream_end
  vault    36 bytes key, u32 blocksize, u64 data_offset, u64 data_size,
           u32 run_count, runs of (u32 first, u32 count)
  udif     u32 chunk_count, chunks of (u32 kind, u64 sector, u64 sector_count, u64 comp_offset, u64 comp_length)
  volume   u64 offset
  entries  u32 entry_count, then per entry:
             u8 type (1 dir, 2 file, 3 symlink), u8 flags (bit 0: pseudo sign after install),
             u16 mode, u32 uid, u32 gid, u16 path_len, path,
             for files and symlinks: u64 size, 32 bytes sha256, u8 source kind, source body
  trailer  32 bytes sha256 of everything before it

source bodies:
  1 ranges   ranges
  2 decmpfs  ranges (xattr), ranges (resource fork, empty for inline data)
  3 recipe   u32 op_count, ops of u8 tag then (0 copy: u64 offset, u32 length) or (1 literal: u32 length, bytes)
  ranges     u32 count, then (u64 volume_offset, u32 length) pairs
"""
from __future__ import annotations

import hashlib
import struct

from .errors import FormatError

MAGIC = b"SPMF"
VERSION = 1

TYPE_DIR, TYPE_FILE, TYPE_SYMLINK = 1, 2, 3
TYPES = {"dir": TYPE_DIR, "file": TYPE_FILE, "symlink": TYPE_SYMLINK}
TYPE_NAMES = {v: k for k, v in TYPES.items()}

SRC_RANGES, SRC_DECMPFS, SRC_RECIPE = 1, 2, 3
FLAG_SIGN = 1
OP_COPY, OP_LIT = 0, 1


def _ranges(ranges: list[list[int]]) -> bytes:
    return struct.pack("<I", len(ranges)) + b"".join(struct.pack("<QI", o, n) for o, n in ranges)


def _source(src: dict) -> bytes:
    kind = src["kind"]
    if kind == "ranges":
        return bytes([SRC_RANGES]) + _ranges(src["ranges"])
    if kind == "decmpfs":
        return bytes([SRC_DECMPFS]) + _ranges(src["xattr"]) + _ranges(src.get("rsrc", []))
    if kind == "recipe":
        out = bytearray([SRC_RECIPE]) + struct.pack("<I", len(src["ops"]))
        for op in src["ops"]:
            if op[0] == "c":
                out += struct.pack("<BQI", OP_COPY, op[1], op[2])
            else:
                lit = bytes.fromhex(op[1])
                out += struct.pack("<BI", OP_LIT, len(lit)) + lit
        return bytes(out)
    raise FormatError(f"unknown source kind {kind}")


def encode(m: dict) -> bytes:
    out = bytearray(MAGIC + struct.pack("<I", VERSION))
    src = m["source"]
    url = src["url"].encode()
    out += struct.pack("<Q", src["size"]) + bytes.fromhex(src["sha1"]) + struct.pack("<H", len(url)) + url
    mem = m["member"]
    out += struct.pack("<QQQQ", mem["data_offset"], mem["compressed_size"], mem["size"], mem["stream_end"])
    fv = m["filevault"]
    key = bytes.fromhex(fv["key"])
    if len(key) != 36:
        raise FormatError("filevault key must be 36 bytes")
    out += key + struct.pack("<IQQ", fv["blocksize"], fv["data_offset"], fv["data_size"])
    out += struct.pack("<I", len(fv["chunks"])) + b"".join(struct.pack("<II", a, b) for a, b in fv["chunks"])
    chunks = m["udif"]["chunks"]
    out += struct.pack("<I", len(chunks)) + b"".join(struct.pack("<IQQQQ", *c) for c in chunks)
    out += struct.pack("<Q", m["volume"]["offset"])
    out += struct.pack("<I", len(m["entries"]))
    for e in m["entries"]:
        path = e["path"].encode()
        flags = FLAG_SIGN if "ldid-sign" in e.get("post", []) else 0
        out += struct.pack("<BBHIIH", TYPES[e["type"]], flags, e["mode"], e["uid"], e["gid"], len(path)) + path
        if e["type"] != "dir":
            out += struct.pack("<Q", e["size"]) + bytes.fromhex(e["sha256"])
            out += _source(e.get("source") or e["target"])
    out += hashlib.sha256(out).digest()
    return bytes(out)


class _Reader:
    def __init__(self, data: bytes) -> None:
        self.data = data
        self.pos = 0

    def take(self, n: int) -> bytes:
        if self.pos + n > len(self.data):
            raise FormatError("binary manifest truncated")
        out = self.data[self.pos : self.pos + n]
        self.pos += n
        return out

    def unpack(self, fmt: str):
        return struct.unpack("<" + fmt, self.take(struct.calcsize("<" + fmt)))

    def ranges(self) -> list[list[int]]:
        (count,) = self.unpack("I")
        return [list(self.unpack("QI")) for _ in range(count)]


def decode(data: bytes) -> dict:
    """inverse of encode, used to prove the format round trips."""
    if len(data) < 40 or hashlib.sha256(data[:-32]).digest() != data[-32:]:
        raise FormatError("binary manifest checksum mismatch")
    r = _Reader(data[:-32])
    if r.take(4) != MAGIC or r.unpack("I")[0] != VERSION:
        raise FormatError("not a version 1 spmf manifest")
    (size,) = r.unpack("Q")
    sha1 = r.take(20).hex()
    (url_len,) = r.unpack("H")
    url = r.take(url_len).decode()
    data_offset, compressed, msize, stream_end = r.unpack("QQQQ")
    key = r.take(36).hex()
    bs, fv_off, fv_size = r.unpack("IQQ")
    (nruns,) = r.unpack("I")
    runs = [list(r.unpack("II")) for _ in range(nruns)]
    (nchunks,) = r.unpack("I")
    chunks = [list(r.unpack("IQQQQ")) for _ in range(nchunks)]
    (voff,) = r.unpack("Q")
    (nentries,) = r.unpack("I")
    entries = []
    for _ in range(nentries):
        etype, flags, mode, uid, gid, plen = r.unpack("BBHIIH")
        e = {"path": r.take(plen).decode(), "type": TYPE_NAMES[etype], "mode": mode, "uid": uid, "gid": gid}
        if flags & FLAG_SIGN:
            e["post"] = ["ldid-sign"]
        if etype != TYPE_DIR:
            (e["size"],) = r.unpack("Q")
            e["sha256"] = r.take(32).hex()
            (kind,) = r.unpack("B")
            if kind == SRC_RANGES:
                src = {"kind": "ranges", "ranges": r.ranges()}
            elif kind == SRC_DECMPFS:
                src = {"kind": "decmpfs", "xattr": r.ranges()}
                rsrc = r.ranges()
                if rsrc:
                    src["rsrc"] = rsrc
            elif kind == SRC_RECIPE:
                (nops,) = r.unpack("I")
                ops = []
                for _ in range(nops):
                    (tag,) = r.unpack("B")
                    if tag == OP_COPY:
                        ops.append(["c", *r.unpack("QI")])
                    else:
                        (n,) = r.unpack("I")
                        ops.append(["l", r.take(n).hex()])
                src = {"kind": "recipe", "ops": ops}
            else:
                raise FormatError(f"unknown source kind {kind}")
            e["target" if etype == TYPE_SYMLINK else "source"] = src
        entries.append(e)
    if r.pos != len(r.data):
        raise FormatError("trailing bytes in binary manifest")
    return {
        "source": {"size": size, "sha1": sha1, "url": url},
        "member": {"data_offset": data_offset, "compressed_size": compressed, "size": msize, "stream_end": stream_end},
        "filevault": {"key": key, "blocksize": bs, "data_offset": fv_off, "data_size": fv_size, "chunks": runs},
        "udif": {"chunks": chunks},
        "volume": {"offset": voff},
        "entries": entries,
    }
