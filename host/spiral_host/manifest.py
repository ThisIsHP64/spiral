"""builds the installer manifest: numbers and paths only, never firmware content.

the device streams the ipsw once. the manifest tells it which encrypted chunks to
keep, how to expand them, and how to rebuild each file from volume byte ranges.
"""
from __future__ import annotations

import fnmatch
import hashlib
import plistlib
from dataclasses import dataclass
from pathlib import Path

from . import apm, decmpfs, filevault, hfs, payload, udif, zipmember
from .dyldcache import DyldCache
from .errors import FormatError
from .extract import extract_image
from .ranges import merge

FORMAT_VERSION = 1


@dataclass
class Opened:
    """every layer of the rootfs, opened once and shared by the builder and the tests."""
    ipsw: Path
    member: zipmember.MemberInfo
    fv: filevault.FileVaultReader
    udif: udif.UdifReader
    partition: apm.ApmEntry
    volume: hfs.HfsVolume
    key: str


def open_rootfs(ipsw: Path, key: str, work: Path) -> Opened:
    name = zipmember.largest_dmg(ipsw)
    member = zipmember.member_info(ipsw, name)
    dmg = zipmember.extract_member(ipsw, name, work / name)
    fv = filevault.FileVaultReader(open(dmg, "rb"), key)
    image = udif.UdifReader(fv)
    part = apm.hfs_partition(image)
    volume = hfs.HfsVolume(apm.SliceSource(image, part.byte_offset, part.byte_length))
    return Opened(ipsw, member, fv, image, part, volume, key)


def file_bytes(vol: hfs.HfsVolume, entry: hfs.Entry) -> bytes:
    entry = vol.resolve_hardlink(entry)
    xattr = vol.xattr(entry.cnid, decmpfs.XATTR_NAME)
    if xattr is None:
        return vol.read_spans(vol.data_spans(entry))
    header = decmpfs.parse_header(xattr)
    if header.kind == decmpfs.TYPE_INLINE:
        return decmpfs.decode_inline(xattr)
    if header.kind == decmpfs.TYPE_RESOURCE:
        return decmpfs.decode_resource(xattr, vol.read_spans(vol.rsrc_spans(entry)))
    raise FormatError(f"{vol.path_of(entry)} uses unsupported decmpfs type {header.kind}")


def _file_source(vol: hfs.HfsVolume, entry: hfs.Entry) -> dict:
    entry = vol.resolve_hardlink(entry)
    xattr_spans = vol.xattr_spans(entry.cnid, decmpfs.XATTR_NAME)
    if xattr_spans is None:
        return {"kind": "ranges", "ranges": [list(r) for r in vol.data_spans(entry)]}
    header = decmpfs.parse_header(vol.read_spans(xattr_spans))
    src: dict = {"kind": "decmpfs", "xattr": [list(r) for r in xattr_spans]}
    if header.kind == decmpfs.TYPE_RESOURCE:
        src["rsrc"] = [list(r) for r in vol.rsrc_spans(entry)]
    elif header.kind != decmpfs.TYPE_INLINE:
        raise FormatError(f"{vol.path_of(entry)} uses unsupported decmpfs type {header.kind}")
    return src


def _entry_meta(entry: hfs.Entry, path: str) -> dict:
    return {"path": path, "mode": entry.mode & 0o7777, "uid": entry.uid, "gid": entry.gid}


def _bundle_executable(vol: hfs.HfsVolume, bundle: hfs.Entry) -> str | None:
    try:
        info = vol.lookup(vol.path_of(bundle) + "/Info.plist")
    except FileNotFoundError:
        return None
    return plistlib.loads(file_bytes(vol, info)).get("CFBundleExecutable")


def collect_entries(vol: hfs.HfsVolume, cache_images: set[str]) -> tuple[list[dict], list[str]]:
    """lists payload entries and reports bundle executables that only the cache can supply."""
    entries: list[dict] = []
    missing_executables: list[str] = []
    seen: set[str] = set()

    def add(entry: hfs.Entry) -> None:
        path = vol.path_of(entry)
        if path in seen:
            return
        seen.add(path)
        meta = _entry_meta(entry, path)
        if entry.is_dir:
            meta["type"] = "dir"
            if path.endswith((".bundle", ".assistantBundle", ".assistantUIBundle", ".axbundle")):
                exe = _bundle_executable(vol, entry)
                if exe and not any(vol.entries[c].name == exe for c in entry.children):
                    missing_executables.append(f"{path}/{exe}")
        elif entry.is_symlink:
            meta["type"] = "symlink"
            target = file_bytes(vol, entry)
            meta["target"] = _file_source(vol, entry)
            meta["size"] = len(target)
            meta["sha256"] = hashlib.sha256(target).hexdigest()
        else:
            content = file_bytes(vol, entry)
            meta["type"] = "file"
            meta["size"] = len(content)
            meta["sha256"] = hashlib.sha256(content).hexdigest()
            meta["source"] = _file_source(vol, entry)
        entries.append(meta)

    for tree in payload.TREES:
        for entry in vol.walk(tree):
            add(entry)
    for path in payload.FILES:
        add(vol.lookup(path))
    for pattern in payload.FILE_GLOBS:
        matches = glob_files(vol, pattern)
        if not matches:
            raise FormatError(f"payload pattern matched no files: {pattern}")
        for entry in matches:
            add(entry)

    unresolved = [p for p in missing_executables if p not in cache_images]
    if unresolved:
        raise FormatError(f"bundle executables found neither on disk nor in the cache list: {unresolved}")
    return entries, missing_executables


def glob_files(vol: hfs.HfsVolume, pattern: str) -> list[hfs.Entry]:
    """regular files whose path matches pattern segment by segment, sorted by path."""
    parts = pattern.strip("/").split("/")
    fixed = next((i for i, p in enumerate(parts) if any(c in p for c in "*?[")), len(parts))
    root = "/" + "/".join(parts[:fixed])
    found = []
    for entry in vol.walk(root):
        if entry.is_dir or entry.is_symlink:
            continue
        segs = vol.path_of(entry).strip("/").split("/")
        if len(segs) == len(parts) and all(fnmatch.fnmatchcase(a, b) for a, b in zip(segs, parts)):
            found.append(entry)
    return sorted(found, key=vol.path_of)


def _cache_spans(vol: hfs.HfsVolume, cache_entry: hfs.Entry, offset: int, length: int) -> list[tuple[int, int]]:
    return vol.fork_spans(cache_entry.data, offset, length, cache_entry.cnid, hfs.FORK_DATA)


def extracted_entries(opened: Opened) -> list[dict]:
    vol = opened.volume
    cache_entry = vol.lookup(payload.CACHE_PATH)
    if vol.xattr(cache_entry.cnid, decmpfs.XATTR_NAME) is not None:
        raise FormatError("the shared cache is compressed, which the recipe mapping does not support")
    cache = DyldCache(vol.read_spans(vol.data_spans(cache_entry)))
    out = []
    for path in payload.CACHE_IMAGES:
        result = extract_image(cache, path)
        ops: list[list] = []
        for op in result.recipe.ops:
            if op[0] == "lit":
                ops.append(["l", op[1].hex()])
            else:
                for voff, n in _cache_spans(vol, cache_entry, op[1], op[2]):
                    ops.append(["c", voff, n])
        content = result.recipe.materialize(lambda o, n: cache.data[o : o + n])
        out.append({
            "path": path, "type": "file", "mode": 0o755, "uid": 0, "gid": 0,
            "size": len(content), "sha256": hashlib.sha256(content).hexdigest(),
            # the hash covers the unsigned image; the device pseudo-signs it afterwards
            "source": {"kind": "recipe", "ops": ops}, "post": ["ldid-sign"],
        })
    return out


def volume_ranges(entries: list[dict]) -> list[tuple[int, int]]:
    spans: list[tuple[int, int]] = []
    for e in entries:
        src = e.get("source") or e.get("target")
        if not src:
            continue
        if src["kind"] == "ranges":
            spans += [tuple(r) for r in src["ranges"]]
        elif src["kind"] == "decmpfs":
            spans += [tuple(r) for r in src["xattr"]] + [tuple(r) for r in src.get("rsrc", [])]
        elif src["kind"] == "recipe":
            spans += [(op[1], op[2]) for op in src["ops"] if op[0] == "c"]
    return merge(spans)


def _index_runs(indices: list[int]) -> list[list[int]]:
    runs: list[list[int]] = []
    for i in sorted(indices):
        if runs and runs[-1][0] + runs[-1][1] == i:
            runs[-1][1] += 1
        else:
            runs.append([i, 1])
    return runs


def build(ipsw: Path, key: str, work: Path) -> dict:
    sha1 = zipmember.file_sha1(ipsw)
    if sha1 != payload.SOURCE.sha1:
        raise FormatError(f"ipsw sha1 {sha1} does not match the expected {payload.SOURCE.device} {payload.SOURCE.build}")
    opened = open_rootfs(ipsw, key, work)
    vol = opened.volume
    extracted = extracted_entries(opened)
    entries, missing = collect_entries(vol, {e["path"] for e in extracted})
    by_path = {e["path"]: e for e in extracted}
    for path in missing:
        entries.append(by_path[path])
    entries.sort(key=lambda e: (e["path"].count("/"), e["path"]))

    vranges = volume_ranges(entries)
    chunk_ids: set[int] = set()
    for voff, n in vranges:
        chunk_ids.update(opened.udif.chunks_for(opened.partition.byte_offset + voff, n))
    chunks = [opened.udif.chunks[i] for i in sorted(chunk_ids)]
    data_chunks = [c for c in chunks if c.kind in udif.DATA_CHUNK_TYPES]

    bs = opened.fv.header.blocksize
    fv_ids: set[int] = set()
    for c in data_chunks:
        fv_ids.update(range(c.comp_offset // bs, (c.comp_offset + c.comp_length - 1) // bs + 1))
    stream_end = opened.fv.header.data_offset + (max(fv_ids) + 1) * bs if fv_ids else 0

    return {
        "format": FORMAT_VERSION,
        "source": {"device": payload.SOURCE.device, "version": payload.SOURCE.version, "build": payload.SOURCE.build,
                   "url": payload.SOURCE.url, "size": payload.SOURCE.size, "sha1": payload.SOURCE.sha1},
        "member": {"name": opened.member.name, "method": opened.member.method, "data_offset": opened.member.data_offset,
                   "compressed_size": opened.member.compressed_size, "size": opened.member.size,
                   "stream_end": stream_end},
        "filevault": {"key": "".join(key.split()).lower(), "blocksize": bs,
                      "data_offset": opened.fv.header.data_offset, "data_size": opened.fv.header.data_size,
                      "chunks": _index_runs(list(fv_ids))},
        "udif": {"chunks": [[c.kind, c.sector, c.sector_count, c.comp_offset, c.comp_length] for c in chunks]},
        "volume": {"offset": opened.partition.byte_offset, "block_size": vol.block_size},
        "stats": {"entries": len(entries), "volume_bytes": sum(n for _o, n in vranges),
                  "compressed_bytes": sum(c.comp_length for c in data_chunks),
                  "fv_chunks": len(fv_ids), "udif_chunks": len(chunks)},
        "entries": entries,
    }
