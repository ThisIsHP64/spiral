"""hfs+ transparent compression (decmpfs) decoding for the types ios 5 uses."""
from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass

from .errors import FormatError

XATTR_NAME = "com.apple.decmpfs"
MAGIC = 0x636D7066  # 'cmpf' stored little endian
HEADER_SIZE = 16

TYPE_INLINE = 3
TYPE_RESOURCE = 4

RSRC_HEADER_SIZE = 16
RAW_MARKER = 0xFF


@dataclass(frozen=True)
class Header:
    kind: int
    size: int


def parse_header(xattr: bytes) -> Header:
    if len(xattr) < HEADER_SIZE:
        raise FormatError("decmpfs attribute shorter than its header")
    magic, kind, size = struct.unpack("<IIQ", xattr[:HEADER_SIZE])
    if magic != MAGIC:
        raise FormatError(f"bad decmpfs magic {magic:#x}")
    return Header(kind, size)


def _inflate_block(block: bytes) -> bytes:
    if not block:
        return b""
    # a low nibble of 0xf marks a block stored uncompressed behind a one byte marker
    if block[0] == RAW_MARKER or (block[0] & 0x0F) == 0x0F:
        return block[1:]
    return zlib.decompress(block)


def decode_inline(xattr: bytes) -> bytes:
    header = parse_header(xattr)
    if header.kind != TYPE_INLINE:
        raise FormatError(f"expected inline decmpfs, got type {header.kind}")
    data = _inflate_block(xattr[HEADER_SIZE:])
    if len(data) != header.size:
        raise FormatError(f"inline decmpfs gave {len(data)} bytes, header says {header.size}")
    return data


def decode_resource(xattr: bytes, rsrc: bytes) -> bytes:
    header = parse_header(xattr)
    if header.kind != TYPE_RESOURCE:
        raise FormatError(f"expected resource decmpfs, got type {header.kind}")
    if len(rsrc) < RSRC_HEADER_SIZE:
        raise FormatError("resource fork shorter than its header")
    data_offset = struct.unpack(">I", rsrc[:4])[0]
    # the resource data starts with its own big endian length, then a little endian block table
    table = data_offset + 4
    if table + 4 > len(rsrc):
        raise FormatError("resource fork block table out of range")
    count = struct.unpack("<I", rsrc[table : table + 4])[0]
    out = bytearray()
    for i in range(count):
        entry = table + 4 + 8 * i
        if entry + 8 > len(rsrc):
            raise FormatError("resource fork block entry out of range")
        boff, blen = struct.unpack("<II", rsrc[entry : entry + 8])
        start = table + boff
        if start + blen > len(rsrc):
            raise FormatError(f"resource fork block {i} out of range")
        out += _inflate_block(rsrc[start : start + blen])
    if len(out) != header.size:
        raise FormatError(f"resource decmpfs gave {len(out)} bytes, header says {header.size}")
    return bytes(out)
