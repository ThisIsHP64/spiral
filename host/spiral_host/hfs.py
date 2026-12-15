"""read only hfs+/hfsx reader that resolves files to exact volume byte ranges.

the manifest never ships file contents, only where they live, so every fork is
described as a list of (volume_offset, length) spans that the device copies.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Iterator, Protocol

from .errors import FormatError

VOLUME_HEADER_OFFSET = 1024
SIGNATURES = (b"H+", b"HX")

REC_FOLDER = 1
REC_FILE = 2
REC_FOLDER_THREAD = 3
REC_FILE_THREAD = 4

NODE_LEAF = -1
NODE_INDEX = 0

ATTR_INLINE = 0x10
ATTR_FORK = 0x20

ROOT_PARENT_ID = 1
ROOT_FOLDER_ID = 2
EXTENTS_FILE_ID = 3
CATALOG_FILE_ID = 4
ATTRIBUTES_FILE_ID = 8

FORK_DATA = 0x00
FORK_RSRC = 0xFF

S_IFMT = 0o170000
S_IFLNK = 0o120000


class ByteSource(Protocol):
    size: int

    def read(self, offset: int, length: int) -> bytes: ...


@dataclass
class Fork:
    logical_size: int
    total_blocks: int
    extents: list[tuple[int, int]]  # (start_block, block_count)


@dataclass
class Entry:
    cnid: int
    parent: int
    name: str
    is_dir: bool
    mode: int
    uid: int
    gid: int
    file_type: bytes = b""
    creator: bytes = b""
    special: int = 0
    data: Fork | None = None
    rsrc: Fork | None = None
    children: list[int] = field(default_factory=list)

    @property
    def is_symlink(self) -> bool:
        return (self.mode & S_IFMT) == S_IFLNK or (self.file_type == b"slnk" and self.creator == b"rhap")

    @property
    def is_hardlink(self) -> bool:
        return self.file_type == b"hlnk" and self.creator == b"hfs+"


def parse_fork(raw: bytes) -> Fork:
    logical, _clump, total = struct.unpack(">QII", raw[:16])
    extents = []
    for i in range(8):
        start, count = struct.unpack(">II", raw[16 + 8 * i : 24 + 8 * i])
        if count:
            extents.append((start, count))
    return Fork(logical, total, extents)


def _unistr(raw: bytes) -> str:
    n = struct.unpack(">H", raw[:2])[0]
    return raw[2 : 2 + 2 * n].decode("utf-16-be", errors="surrogatepass")


class BTree:
    """minimal b-tree access: iterates leaf records in order through the leaf chain."""

    def __init__(self, volume: "HfsVolume", fork: Fork, file_id: int) -> None:
        self.volume = volume
        self.fork = fork
        self.file_id = file_id
        header = volume.read_fork(fork, 0, 512, file_id, FORK_DATA)
        if struct.unpack(">b", header[8:9])[0] != 1:
            raise FormatError(f"b-tree {file_id} node 0 is not a header node")
        (self.depth, self.root, self.leaf_records, self.first_leaf, self.last_leaf,
         self.node_size) = struct.unpack(">HIIIIH", header[14:34])
        if self.node_size < 512 or self.node_size & (self.node_size - 1):
            raise FormatError(f"b-tree {file_id} has node size {self.node_size}")

    def node(self, number: int) -> bytes:
        return self.volume.read_fork(self.fork, number * self.node_size, self.node_size, self.file_id, FORK_DATA)

    def node_spans(self, number: int, offset: int, length: int) -> list[tuple[int, int]]:
        return self.volume.fork_spans(self.fork, number * self.node_size + offset, length, self.file_id, FORK_DATA)

    def records(self, node: bytes) -> list[tuple[int, int]]:
        """(start, end) byte offsets of each record within a node."""
        count = struct.unpack(">H", node[10:12])[0]
        size = self.node_size
        offs = [struct.unpack(">H", node[size - 2 * (i + 1) : size - 2 * i])[0] for i in range(count + 1)]
        return [(offs[i], offs[i + 1]) for i in range(count)]

    def leaves(self) -> Iterator[tuple[int, bytes, int, int]]:
        """yields (node_number, node_bytes, record_start, record_end) for every leaf record."""
        number = self.first_leaf
        seen: set[int] = set()
        while number:
            if number in seen:
                raise FormatError(f"b-tree {self.file_id} leaf chain loops at node {number}")
            seen.add(number)
            node = self.node(number)
            if struct.unpack(">b", node[8:9])[0] != NODE_LEAF:
                raise FormatError(f"b-tree {self.file_id} node {number} in leaf chain is not a leaf")
            for start, end in self.records(node):
                yield number, node, start, end
            number = struct.unpack(">I", node[0:4])[0]


class HfsVolume:
    def __init__(self, src: ByteSource) -> None:
        self.src = src
        vh = src.read(VOLUME_HEADER_OFFSET, 512)
        if vh[:2] not in SIGNATURES:
            raise FormatError("no hfs+ or hfsx volume header")
        self.block_size = struct.unpack(">I", vh[40:44])[0]
        self.total_blocks = struct.unpack(">I", vh[44:48])[0]
        self.extents_fork = parse_fork(vh[192:272])
        self.catalog_fork = parse_fork(vh[272:352])
        self.attributes_fork = parse_fork(vh[352:432])
        self._overflow: dict[tuple[int, int], list[tuple[int, list[tuple[int, int]]]]] = {}
        self._overflow_loaded = False
        self.extents_tree = BTree(self, self.extents_fork, EXTENTS_FILE_ID)
        self._load_overflow()
        self.catalog = BTree(self, self.catalog_fork, CATALOG_FILE_ID)
        self.attributes = BTree(self, self.attributes_fork, ATTRIBUTES_FILE_ID) if self.attributes_fork.logical_size else None
        self.entries: dict[int, Entry] = {}
        self._load_catalog()
        self._xattr_index: dict[int, dict[str, tuple[int, int, int]]] | None = None

    def _load_overflow(self) -> None:
        if not self.extents_fork.logical_size:
            self._overflow_loaded = True
            return
        for _n, node, start, _end in self.extents_tree.leaves():
            key_len = struct.unpack(">H", node[start : start + 2])[0]
            fork_type, _pad, file_id, start_block = struct.unpack(">BBII", node[start + 2 : start + 12])
            rec = node[start + 2 + key_len : start + 2 + key_len + 64]
            extents = []
            for i in range(8):
                s, c = struct.unpack(">II", rec[8 * i : 8 * i + 8])
                if c:
                    extents.append((s, c))
            self._overflow.setdefault((file_id, fork_type), []).append((start_block, extents))
        for lst in self._overflow.values():
            lst.sort()
        self._overflow_loaded = True

    def all_extents(self, fork: Fork, file_id: int, fork_type: int) -> list[tuple[int, int]]:
        extents = list(fork.extents)
        have = sum(c for _s, c in extents)
        if have < fork.total_blocks:
            if not self._overflow_loaded:
                raise FormatError("extents overflow needed before it was loaded")
            for _start, more in self._overflow.get((file_id, fork_type), []):
                extents.extend(more)
            have = sum(c for _s, c in extents)
            if have < fork.total_blocks:
                raise FormatError(f"file {file_id} fork {fork_type:#x} is missing {fork.total_blocks - have} blocks")
        return extents

    def fork_spans(self, fork: Fork, offset: int, length: int, file_id: int, fork_type: int) -> list[tuple[int, int]]:
        """maps a logical range of a fork to volume byte spans, splitting at extent boundaries."""
        if offset < 0 or length < 0 or offset + length > fork.total_blocks * self.block_size:
            raise FormatError(f"fork range {offset}+{length} beyond file {file_id} allocation")
        spans = []
        pos = offset
        end = offset + length
        logical_start = 0
        for start_block, count in self.all_extents(fork, file_id, fork_type):
            ext_len = count * self.block_size
            if pos < logical_start + ext_len and pos < end:
                within = pos - logical_start
                take = min(ext_len - within, end - pos)
                spans.append((start_block * self.block_size + within, take))
                pos += take
            logical_start += ext_len
            if pos >= end:
                break
        if pos < end:
            raise FormatError(f"could not map fork range {offset}+{length} of file {file_id}")
        return spans

    def read_spans(self, spans: list[tuple[int, int]]) -> bytes:
        return b"".join(self.src.read(off, n) for off, n in spans)

    def read_fork(self, fork: Fork, offset: int, length: int, file_id: int, fork_type: int) -> bytes:
        return self.read_spans(self.fork_spans(fork, offset, length, file_id, fork_type))

    def _load_catalog(self) -> None:
        threads: dict[int, tuple[int, str]] = {}
        for _n, node, start, end in self.catalog.leaves():
            key_len = struct.unpack(">H", node[start : start + 2])[0]
            parent = struct.unpack(">I", node[start + 2 : start + 6])[0]
            name = _unistr(node[start + 6 : start + 2 + key_len])
            rec = node[start + 2 + key_len : end]
            kind = struct.unpack(">h", rec[:2])[0]
            if kind in (REC_FOLDER_THREAD, REC_FILE_THREAD):
                continue
            if kind == REC_FOLDER:
                cnid = struct.unpack(">I", rec[8:12])[0]
                uid, gid, _admin, _owner, mode = struct.unpack(">IIBBH", rec[32:44])
                self.entries[cnid] = Entry(cnid, parent, name, True, mode, uid, gid)
            elif kind == REC_FILE:
                cnid = struct.unpack(">I", rec[8:12])[0]
                uid, gid, _admin, _owner, mode, special = struct.unpack(">IIBBHI", rec[32:48])
                ftype, creator = rec[48:52], rec[52:56]
                self.entries[cnid] = Entry(cnid, parent, name, False, mode, uid, gid, ftype, creator, special,
                                           parse_fork(rec[88:168]), parse_fork(rec[168:248]))
            else:
                raise FormatError(f"unknown catalog record type {kind}")
        for cnid, entry in self.entries.items():
            parent = self.entries.get(entry.parent)
            if parent is not None and cnid != ROOT_FOLDER_ID:
                parent.children.append(cnid)
        if ROOT_FOLDER_ID not in self.entries:
            raise FormatError("catalog has no root folder")

    def lookup(self, path: str) -> Entry:
        entry = self.entries[ROOT_FOLDER_ID]
        for part in [p for p in path.split("/") if p]:
            if not entry.is_dir:
                raise FileNotFoundError(path)
            match = next((self.entries[c] for c in entry.children if self.entries[c].name == part), None)
            if match is None:
                raise FileNotFoundError(path)
            entry = match
        return entry

    def path_of(self, entry: Entry) -> str:
        parts = []
        while entry.cnid != ROOT_FOLDER_ID:
            parts.append(entry.name)
            entry = self.entries[entry.parent]
        return "/" + "/".join(reversed(parts))

    def walk(self, path: str) -> Iterator[Entry]:
        """depth first listing of a subtree, the root of the subtree included, children sorted by name."""
        stack = [self.lookup(path)]
        while stack:
            entry = stack.pop()
            yield entry
            if entry.is_dir:
                stack.extend(sorted((self.entries[c] for c in entry.children), key=lambda e: e.name, reverse=True))

    def resolve_hardlink(self, entry: Entry) -> Entry:
        if not entry.is_hardlink:
            return entry
        for candidate in self.entries.values():
            if candidate.name == f"iNode{entry.special}" and not candidate.is_dir:
                return candidate
        raise FormatError(f"hard link {entry.name} points at missing inode {entry.special}")

    def _build_xattr_index(self) -> dict[int, dict[str, tuple[int, int, int]]]:
        """file id -> attribute name -> (node number, record start, record end)."""
        index: dict[int, dict[str, tuple[int, int, int]]] = {}
        if self.attributes is None:
            return index
        for number, node, start, end in self.attributes.leaves():
            key_len = struct.unpack(">H", node[start : start + 2])[0]
            file_id, start_block, name_len = struct.unpack(">IIH", node[start + 4 : start + 14])
            if start_block:
                continue
            name = node[start + 14 : start + 14 + 2 * name_len].decode("utf-16-be", errors="surrogatepass")
            index.setdefault(file_id, {})[name] = (number, start + 2 + key_len, end)
        return index

    def xattr_spans(self, cnid: int, name: str) -> list[tuple[int, int]] | None:
        """volume spans holding an attribute's value, or none when the file lacks it."""
        if self._xattr_index is None:
            self._xattr_index = self._build_xattr_index()
        loc = self._xattr_index.get(cnid, {}).get(name)
        if loc is None or self.attributes is None:
            return None
        number, rec_start, rec_end = loc
        node = self.attributes.node(number)
        kind = struct.unpack(">I", node[rec_start : rec_start + 4])[0]
        if kind == ATTR_INLINE:
            size = struct.unpack(">I", node[rec_start + 12 : rec_start + 16])[0]
            if rec_start + 16 + size > rec_end:
                raise FormatError(f"inline attribute {name} of {cnid} overruns its record")
            return self.attributes.node_spans(number, rec_start + 16, size)
        if kind == ATTR_FORK:
            fork = parse_fork(node[rec_start + 8 : rec_start + 88])
            # attribute forks are not in the extents overflow keyed by cnid, so only inline extents are valid
            if sum(c for _s, c in fork.extents) < fork.total_blocks:
                raise FormatError(f"fragmented attribute fork {name} of {cnid} is not supported")
            return self.fork_spans(fork, 0, fork.logical_size, -1, FORK_DATA)
        raise FormatError(f"attribute {name} of {cnid} has unsupported record type {kind:#x}")

    def xattr(self, cnid: int, name: str) -> bytes | None:
        spans = self.xattr_spans(cnid, name)
        return None if spans is None else self.read_spans(spans)

    def data_spans(self, entry: Entry) -> list[tuple[int, int]]:
        assert entry.data is not None
        return self.fork_spans(entry.data, 0, entry.data.logical_size, entry.cnid, FORK_DATA)

    def rsrc_spans(self, entry: Entry) -> list[tuple[int, int]]:
        assert entry.rsrc is not None
        return self.fork_spans(entry.rsrc, 0, entry.rsrc.logical_size, entry.cnid, FORK_RSRC)
