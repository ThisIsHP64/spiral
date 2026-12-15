"""locates a member inside an ipsw zip and extracts it to disk for random access."""
from __future__ import annotations

import hashlib
import shutil
import struct
import zipfile
from dataclasses import dataclass
from pathlib import Path

from .errors import FormatError

LOCAL_HEADER_SIG = 0x04034B50
LOCAL_HEADER_SIZE = 30
COPY_CHUNK = 1 << 20


@dataclass(frozen=True)
class MemberInfo:
    name: str
    method: int
    data_offset: int
    compressed_size: int
    size: int
    crc32: int


def member_info(zip_path: Path, name: str) -> MemberInfo:
    """returns where a member's compressed bytes start, which the device needs to begin inflating."""
    with zipfile.ZipFile(zip_path) as zf:
        try:
            info = zf.getinfo(name)
        except KeyError:
            raise FormatError(f"{name} is not in {zip_path}") from None
    with open(zip_path, "rb") as f:
        f.seek(info.header_offset)
        header = f.read(LOCAL_HEADER_SIZE)
    if len(header) != LOCAL_HEADER_SIZE or struct.unpack("<I", header[:4])[0] != LOCAL_HEADER_SIG:
        raise FormatError(f"bad local header for {name}")
    # the local header carries its own name and extra lengths, which can differ from the central directory
    name_len, extra_len = struct.unpack("<HH", header[26:30])
    return MemberInfo(
        name=name,
        method=info.compress_type,
        data_offset=info.header_offset + LOCAL_HEADER_SIZE + name_len + extra_len,
        compressed_size=info.compress_size,
        size=info.file_size,
        crc32=info.CRC,
    )


def largest_dmg(zip_path: Path) -> str:
    """the root filesystem is always the largest dmg in an ipsw."""
    with zipfile.ZipFile(zip_path) as zf:
        dmgs = [i for i in zf.infolist() if i.filename.endswith(".dmg") and "/" not in i.filename]
    if not dmgs:
        raise FormatError(f"no dmg members in {zip_path}")
    return max(dmgs, key=lambda i: i.file_size).filename


def extract_member(zip_path: Path, name: str, dest: Path) -> Path:
    """extracts a member once; a finished extraction is reused if its size matches."""
    info = member_info(zip_path, name)
    if dest.is_file() and dest.stat().st_size == info.size:
        return dest
    dest.parent.mkdir(parents=True, exist_ok=True)
    partial = dest.with_suffix(dest.suffix + ".part")
    with zipfile.ZipFile(zip_path) as zf, zf.open(name) as src, open(partial, "wb") as out:
        shutil.copyfileobj(src, out, COPY_CHUNK)
    partial.replace(dest)
    return dest


def file_sha1(path: Path) -> str:
    h = hashlib.sha1()
    with open(path, "rb") as f:
        while chunk := f.read(COPY_CHUNK):
            h.update(chunk)
    return h.hexdigest()
