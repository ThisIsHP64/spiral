"""apple partition map parsing, used to find the hfs volume inside the expanded rootfs image."""
from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Protocol

from .errors import FormatError

HFS_TYPES = ("Apple_HFS", "Apple_HFSX")


class ByteSource(Protocol):
    size: int

    def read(self, offset: int, length: int) -> bytes: ...


@dataclass(frozen=True)
class ApmEntry:
    name: str
    kind: str
    start_block: int
    block_count: int
    block_size: int

    @property
    def byte_offset(self) -> int:
        return self.start_block * self.block_size

    @property
    def byte_length(self) -> int:
        return self.block_count * self.block_size


def _cstr(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("ascii", errors="replace")


def read_map(src: ByteSource) -> list[ApmEntry]:
    block0 = src.read(0, 512)
    if block0[:2] != b"ER":
        raise FormatError("no apple partition map driver descriptor")
    block_size = struct.unpack(">H", block0[2:4])[0] or 512
    first = src.read(block_size, 512)
    if first[:2] != b"PM":
        raise FormatError("no apple partition map entries")
    count = struct.unpack(">I", first[4:8])[0]
    entries = []
    for i in range(count):
        raw = src.read(block_size * (1 + i), 512)
        if raw[:2] != b"PM":
            raise FormatError(f"partition map entry {i} has a bad signature")
        start, length = struct.unpack(">II", raw[8:16])
        entries.append(ApmEntry(_cstr(raw[16:48]), _cstr(raw[48:80]), start, length, block_size))
    return entries


def hfs_partition(src: ByteSource) -> ApmEntry:
    found = [e for e in read_map(src) if e.kind in HFS_TYPES]
    if len(found) != 1:
        raise FormatError(f"expected one hfs partition, found {len(found)}")
    return found[0]


class SliceSource:
    """a window onto another byte source, so the hfs reader can treat the partition as a whole disk."""

    def __init__(self, src: ByteSource, offset: int, size: int) -> None:
        self._src = src
        self.offset = offset
        self.size = size

    def read(self, offset: int, length: int) -> bytes:
        if offset < 0 or length < 0 or offset + length > self.size:
            raise FormatError(f"read {offset}+{length} outside slice of {self.size} bytes")
        return self._src.read(self.offset + offset, length)
