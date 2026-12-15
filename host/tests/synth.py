"""builders for small synthetic images so layers can be tested without firmware."""
from __future__ import annotations

import plistlib
import struct
import zlib

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from spiral_host import filevault

TEST_KEY = "00112233445566778899aabbccddeeff" + "0123456789abcdef0123456789abcdef01234567"


def filevault_image(plain: bytes, blocksize: int = 4096, data_offset: int = 4096) -> bytes:
    aes_key, hmac_key = filevault.split_key(TEST_KEY)
    padded = plain + bytes(-len(plain) % blocksize)
    header = bytearray(data_offset)
    header[0:8] = b"encrcdsa"
    header[8:12] = struct.pack(">I", 2)
    header[52:56] = struct.pack(">I", blocksize)
    header[56:72] = struct.pack(">QQ", len(plain), data_offset)
    out = bytearray(header)
    for i in range(len(padded) // blocksize):
        enc = Cipher(algorithms.AES(aes_key), modes.CBC(filevault.chunk_iv(hmac_key, i))).encryptor()
        out += enc.update(padded[i * blocksize : (i + 1) * blocksize]) + enc.finalize()
    return bytes(out)


def udif_image(sectors: bytes, chunk_sectors: int = 4, zero_tail_sectors: int = 2) -> bytes:
    """one partition made of zlib chunks plus a trailing zero chunk."""
    assert len(sectors) % 512 == 0
    data = bytearray()
    entries = []
    nsect = len(sectors) // 512
    for start in range(0, nsect, chunk_sectors):
        count = min(chunk_sectors, nsect - start)
        comp = zlib.compress(sectors[start * 512 : (start + count) * 512])
        entries.append((0x80000005, start, count, len(data), len(comp)))
        data += comp
    entries.append((0x00000000, nsect, zero_tail_sectors, len(data), 0))
    entries.append((0xFFFFFFFF, nsect + zero_tail_sectors, 0, len(data), 0))
    total = nsect + zero_tail_sectors

    mish = bytearray(204)
    mish[0:4] = b"mish"
    mish[4:8] = struct.pack(">I", 1)
    mish[8:24] = struct.pack(">QQ", 0, total)
    mish[200:204] = struct.pack(">I", len(entries))
    for kind, sec, cnt, coff, clen in entries:
        mish += struct.pack(">IIQQQQ", kind, 0, sec, cnt, coff, clen)
    xml = plistlib.dumps({"resource-fork": {"blkx": [{"Name": "disk image (Apple_HFSX : 1)", "Data": bytes(mish)}]}})

    koly = bytearray(512)
    koly[0:4] = b"koly"
    koly[24:32] = struct.pack(">Q", 0)
    koly[216:232] = struct.pack(">QQ", len(data), len(xml))
    koly[492:500] = struct.pack(">Q", total)
    return bytes(data) + xml + bytes(koly)


def decmpfs_inline(payload: bytes, raw: bool = False) -> bytes:
    body = b"\xff" + payload if raw else zlib.compress(payload)
    return struct.pack("<IIQ", 0x636D7066, 3, len(payload)) + body


def decmpfs_resource(payload: bytes, block: int = 65536) -> tuple[bytes, bytes]:
    blocks = [zlib.compress(payload[i : i + block]) for i in range(0, len(payload), block)]
    table = struct.pack("<I", len(blocks))
    offset = 4 + 8 * len(blocks)
    for b in blocks:
        table += struct.pack("<II", offset, len(b))
        offset += len(b)
    body = table + b"".join(blocks)
    data_offset = 256
    rsrc = bytearray(data_offset)
    rsrc[0:4] = struct.pack(">I", data_offset)
    rsrc += struct.pack(">I", len(body)) + body
    xattr = struct.pack("<IIQ", 0x636D7066, 4, len(payload))
    return xattr, bytes(rsrc)


class BytesSource:
    def __init__(self, data: bytes) -> None:
        self.data = data
        self.size = len(data)

    def read(self, offset: int, length: int) -> bytes:
        assert 0 <= offset and offset + length <= self.size
        return self.data[offset : offset + length]
