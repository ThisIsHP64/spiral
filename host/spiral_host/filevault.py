"""random access reader for filevault v2 (encrcdsa) images, the encryption layer of an ios rootfs."""
from __future__ import annotations

import hashlib
import hmac
import struct
from dataclasses import dataclass
from typing import BinaryIO

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from .errors import FormatError
from .ranges import RangeRecorder

MAGIC = b"encrcdsa"
HEADER_SIZE = 72
KEY_SIZE = 36


@dataclass(frozen=True)
class Header:
    blocksize: int
    data_size: int
    data_offset: int


def parse_header(raw: bytes) -> Header:
    if len(raw) < HEADER_SIZE or raw[:8] != MAGIC:
        raise FormatError("not an encrcdsa image")
    version = struct.unpack(">I", raw[8:12])[0]
    if version != 2:
        raise FormatError(f"unsupported encrcdsa version {version}")
    blocksize = struct.unpack(">I", raw[52:56])[0]
    data_size, data_offset = struct.unpack(">QQ", raw[56:72])
    if blocksize == 0 or blocksize % 16:
        raise FormatError(f"bad blocksize {blocksize}")
    return Header(blocksize, data_size, data_offset)


def split_key(hex_key: str) -> tuple[bytes, bytes]:
    key = bytes.fromhex("".join(hex_key.split()))
    if len(key) != KEY_SIZE:
        raise FormatError(f"key must be {KEY_SIZE} bytes, got {len(key)}")
    return key[:16], key[16:]


def chunk_iv(hmac_key: bytes, index: int) -> bytes:
    # every chunk has its own iv, which is what lets the device decrypt chunks independently
    return hmac.new(hmac_key, struct.pack(">I", index), hashlib.sha1).digest()[:16]


def decrypt_chunk(aes_key: bytes, hmac_key: bytes, index: int, data: bytes) -> bytes:
    dec = Cipher(algorithms.AES(aes_key), modes.CBC(chunk_iv(hmac_key, index))).decryptor()
    return dec.update(data) + dec.finalize()


class FileVaultReader:
    """exposes the decrypted plaintext as a seekable byte space and records which chunks were used."""

    def __init__(self, f: BinaryIO, hex_key: str, cache_chunks: int = 4096) -> None:
        self._f = f
        f.seek(0)
        self.header = parse_header(f.read(HEADER_SIZE))
        self._aes, self._hmac = split_key(hex_key)
        self._cache: dict[int, bytes] = {}
        self._cache_limit = cache_chunks
        self.chunks_used: set[int] = set()

    @property
    def size(self) -> int:
        return self.header.data_size

    def _chunk(self, index: int) -> bytes:
        cached = self._cache.get(index)
        if cached is not None:
            return cached
        bs = self.header.blocksize
        self._f.seek(self.header.data_offset + index * bs)
        raw = self._f.read(bs)
        if len(raw) != bs:
            raise FormatError(f"truncated image at chunk {index}")
        plain = decrypt_chunk(self._aes, self._hmac, index, raw)
        if len(self._cache) >= self._cache_limit:
            self._cache.clear()
        self._cache[index] = plain
        return plain

    def read(self, offset: int, length: int) -> bytes:
        if offset < 0 or length < 0 or offset + length > self.size:
            raise FormatError(f"read {offset}+{length} outside plaintext of {self.size} bytes")
        bs = self.header.blocksize
        out = bytearray()
        pos = offset
        end = offset + length
        while pos < end:
            index, within = divmod(pos, bs)
            self.chunks_used.add(index)
            take = min(bs - within, end - pos)
            out += self._chunk(index)[within : within + take]
            pos += take
        return bytes(out)

    def chunk_ciphertext_range(self, index: int) -> tuple[int, int]:
        """offset and length of a chunk inside the encrypted dmg, which is what the device streams."""
        bs = self.header.blocksize
        return self.header.data_offset + index * bs, bs

    def record_plain(self, recorder: RangeRecorder, offset: int, length: int) -> None:
        recorder.add(offset, length)
