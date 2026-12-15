"""random access reader for apple udif disk images (the koly trailer and blkx chunk tables)."""
from __future__ import annotations

import bisect
import bz2
import plistlib
import struct
import zlib
from dataclasses import dataclass
from typing import Protocol

from .errors import FormatError

SECTOR = 512
KOLY_SIZE = 512

CHUNK_ZERO = 0x00000000
CHUNK_RAW = 0x00000001
CHUNK_IGNORE = 0x00000002
CHUNK_ZLIB = 0x80000005
CHUNK_BZ2 = 0x80000006
CHUNK_COMMENT = 0x7FFFFFFE
CHUNK_END = 0xFFFFFFFF

DATA_CHUNK_TYPES = {CHUNK_RAW, CHUNK_ZLIB, CHUNK_BZ2}
ZERO_CHUNK_TYPES = {CHUNK_ZERO, CHUNK_IGNORE}


class ByteSource(Protocol):
    size: int

    def read(self, offset: int, length: int) -> bytes: ...


@dataclass(frozen=True)
class Chunk:
    kind: int
    sector: int
    sector_count: int
    comp_offset: int
    comp_length: int

    @property
    def byte_offset(self) -> int:
        return self.sector * SECTOR

    @property
    def byte_length(self) -> int:
        return self.sector_count * SECTOR


@dataclass(frozen=True)
class Partition:
    name: str
    sector: int
    sector_count: int


class UdifReader:
    """maps the expanded image onto compressed chunks; reads decompress only the chunks they touch."""

    def __init__(self, src: ByteSource, cache_chunks: int = 64) -> None:
        self._src = src
        koly = src.read(src.size - KOLY_SIZE, KOLY_SIZE)
        if koly[:4] != b"koly":
            raise FormatError("no koly trailer")
        self.data_fork_offset = struct.unpack(">Q", koly[24:32])[0]
        xml_off, xml_len = struct.unpack(">QQ", koly[216:232])
        self.sector_count = struct.unpack(">Q", koly[492:500])[0]
        try:
            plist = plistlib.loads(src.read(xml_off, xml_len))
            blkx = plist["resource-fork"]["blkx"]
        except (plistlib.InvalidFileException, KeyError, TypeError) as exc:
            raise FormatError(f"bad udif resource plist: {exc}") from None

        self.partitions: list[Partition] = []
        chunks: list[Chunk] = []
        for entry in blkx:
            mish = entry.get("Data", b"")
            if mish[:4] != b"mish":
                continue
            base_sector, base_count = struct.unpack(">QQ", mish[8:24])
            data_off = struct.unpack(">Q", mish[24:32])[0]
            n = struct.unpack(">I", mish[200:204])[0]
            self.partitions.append(Partition(entry.get("Name", ""), base_sector, base_count))
            for i in range(n):
                kind, _comment, sec, cnt, coff, clen = struct.unpack(">IIQQQQ", mish[204 + 40 * i : 244 + 40 * i])
                if kind in (CHUNK_END, CHUNK_COMMENT):
                    continue
                if kind not in DATA_CHUNK_TYPES | ZERO_CHUNK_TYPES:
                    raise FormatError(f"unsupported udif chunk type {kind:#x}")
                chunks.append(Chunk(kind, base_sector + sec, cnt, self.data_fork_offset + data_off + coff, clen))
        chunks.sort(key=lambda c: c.sector)
        self.chunks = chunks
        self._starts = [c.sector for c in chunks]
        self._cache: dict[int, bytes] = {}
        self._cache_limit = cache_chunks
        self.chunks_used: set[int] = set()

    @property
    def size(self) -> int:
        return self.sector_count * SECTOR

    def _chunk_index(self, sector: int) -> int:
        i = bisect.bisect_right(self._starts, sector) - 1
        if i < 0 or sector >= self.chunks[i].sector + self.chunks[i].sector_count:
            raise FormatError(f"sector {sector} is not covered by any chunk")
        return i

    def expand(self, chunk: Chunk) -> bytes:
        if chunk.kind in ZERO_CHUNK_TYPES:
            return bytes(chunk.byte_length)
        raw = self._src.read(chunk.comp_offset, chunk.comp_length)
        if chunk.kind == CHUNK_RAW:
            data = raw
        elif chunk.kind == CHUNK_ZLIB:
            data = zlib.decompress(raw)
        else:
            data = bz2.decompress(raw)
        if len(data) < chunk.byte_length:
            raise FormatError(f"chunk at sector {chunk.sector} expanded short")
        return data[: chunk.byte_length]

    def _chunk_data(self, i: int) -> bytes:
        cached = self._cache.get(i)
        if cached is None:
            cached = self.expand(self.chunks[i])
            if len(self._cache) >= self._cache_limit:
                self._cache.clear()
            self._cache[i] = cached
        return cached

    def read(self, offset: int, length: int) -> bytes:
        if offset < 0 or length < 0 or offset + length > self.size:
            raise FormatError(f"read {offset}+{length} outside image of {self.size} bytes")
        out = bytearray()
        pos = offset
        end = offset + length
        while pos < end:
            i = self._chunk_index(pos // SECTOR)
            c = self.chunks[i]
            self.chunks_used.add(i)
            within = pos - c.byte_offset
            take = min(c.byte_length - within, end - pos)
            out += self._chunk_data(i)[within : within + take]
            pos += take
        return bytes(out)

    def chunks_for(self, offset: int, length: int) -> list[int]:
        """indices of the chunks that back a byte range of the expanded image."""
        if length <= 0:
            return []
        first = self._chunk_index(offset // SECTOR)
        last = self._chunk_index((offset + length - 1) // SECTOR)
        return list(range(first, last + 1))
