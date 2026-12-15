"""reference implementation of the on-device installer pipeline, used to prove a manifest is complete.

it reads nothing but the manifest and the raw ipsw bytes, in a single forward pass,
exactly as the device will, then rebuilds every entry and checks its hash.
"""
from __future__ import annotations

import bisect
import bz2
import hashlib
import zlib
from pathlib import Path
from typing import BinaryIO, Callable

from . import decmpfs, filevault
from .errors import FormatError

READ_SIZE = 1 << 20
SECTOR = 512


def _runs_to_set(runs: list[list[int]]) -> set[int]:
    return {start + i for start, count in runs for i in range(count)}


def stream_chunks(f: BinaryIO, manifest: dict, progress: Callable[[int], None] | None = None) -> dict[int, bytes]:
    """inflates the rootfs member forward only and returns the decrypted chunks the manifest asks for."""
    member = manifest["member"]
    fvinfo = manifest["filevault"]
    if member["method"] != 8:
        raise FormatError(f"member compression method {member['method']} is not deflate")
    wanted = _runs_to_set(fvinfo["chunks"])
    aes_key, hmac_key = filevault.split_key(fvinfo["key"])
    bs = fvinfo["blocksize"]
    data_offset = fvinfo["data_offset"]
    end = member["stream_end"]

    f.seek(member["data_offset"])
    inflater = zlib.decompressobj(-15)
    remaining_in = member["compressed_size"]
    produced = 0
    buf = bytearray()
    buf_start = 0  # stream position of buf[0]
    kept: dict[int, bytes] = {}
    while produced < end and remaining_in > 0:
        raw = f.read(min(READ_SIZE, remaining_in))
        if not raw:
            raise FormatError("ipsw ended inside the rootfs member")
        remaining_in -= len(raw)
        out = inflater.decompress(raw)
        buf += out
        produced += len(out)
        pos = 0
        if buf_start < data_offset:
            pos = min(len(buf), data_offset - buf_start)
        # once past the header, positions stay chunk aligned because pos only advances by whole chunks
        while buf_start + pos >= data_offset and len(buf) - pos >= bs:
            index = (buf_start + pos - data_offset) // bs
            if index in wanted:
                kept[index] = filevault.decrypt_chunk(aes_key, hmac_key, index, bytes(buf[pos : pos + bs]))
            pos += bs
        del buf[:pos]
        buf_start += pos
        if progress:
            progress(produced)
    missing = wanted - kept.keys()
    if missing:
        raise FormatError(f"stream ended before {len(missing)} wanted chunks")
    return kept


class SparseVolume:
    """serves volume reads from the expanded udif chunks the manifest listed."""

    def __init__(self, manifest: dict, plain: dict[int, bytes]) -> None:
        bs = manifest["filevault"]["blocksize"]
        self.offset = manifest["volume"]["offset"]
        self.chunks = sorted(manifest["udif"]["chunks"], key=lambda c: c[1])
        self.starts = [c[1] for c in self.chunks]
        self.expanded: dict[int, bytes] = {}
        for i, (kind, sector, count, coff, clen) in enumerate(self.chunks):
            if kind in (0, 2):
                self.expanded[i] = bytes(count * SECTOR)
                continue
            first, last = coff // bs, (coff + clen - 1) // bs
            blob = b"".join(plain[j] for j in range(first, last + 1))
            raw = blob[coff - first * bs : coff - first * bs + clen]
            if kind == 1:
                data = raw
            elif kind == 0x80000005:
                data = zlib.decompress(raw)
            elif kind == 0x80000006:
                data = bz2.decompress(raw)
            else:
                raise FormatError(f"unsupported udif chunk type {kind:#x}")
            self.expanded[i] = data[: count * SECTOR]

    def read(self, voff: int, length: int) -> bytes:
        out = bytearray()
        pos = self.offset + voff
        end = pos + length
        while pos < end:
            i = bisect.bisect_right(self.starts, pos // SECTOR) - 1
            if i < 0:
                raise FormatError(f"volume offset {voff} is not covered by the manifest")
            kind, sector, count, _coff, _clen = self.chunks[i]
            within = pos - sector * SECTOR
            if within >= count * SECTOR:
                raise FormatError(f"volume offset {pos - self.offset} is not covered by the manifest")
            take = min(count * SECTOR - within, end - pos)
            out += self.expanded[i][within : within + take]
            pos += take
        return bytes(out)


def build_entry(vol: SparseVolume, entry: dict) -> bytes | None:
    src = entry.get("source") or entry.get("target")
    if src is None:
        return None
    kind = src["kind"]
    if kind == "ranges":
        return b"".join(vol.read(o, n) for o, n in src["ranges"])
    if kind == "decmpfs":
        xattr = b"".join(vol.read(o, n) for o, n in src["xattr"])
        if "rsrc" in src:
            return decmpfs.decode_resource(xattr, b"".join(vol.read(o, n) for o, n in src["rsrc"]))
        return decmpfs.decode_inline(xattr)
    if kind == "recipe":
        return b"".join(bytes.fromhex(op[1]) if op[0] == "l" else vol.read(op[1], op[2]) for op in src["ops"])
    raise FormatError(f"unknown source kind {kind}")


def verify(ipsw: Path, manifest: dict, out_dir: Path | None = None) -> dict:
    with open(ipsw, "rb") as f:
        plain = stream_chunks(f, manifest)
    vol = SparseVolume(manifest, plain)
    checked = 0
    for entry in manifest["entries"]:
        data = build_entry(vol, entry)
        if data is None:
            continue
        digest = hashlib.sha256(data).hexdigest()
        if len(data) != entry["size"] or digest != entry["sha256"]:
            raise FormatError(f"{entry['path']}: rebuilt {len(data)} bytes {digest}, expected {entry['size']} {entry['sha256']}")
        checked += 1
        if out_dir is not None and entry["type"] == "file":
            dest = out_dir / entry["path"].lstrip("/")
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
    return {"checked": checked, "kept_chunks": len(plain)}
