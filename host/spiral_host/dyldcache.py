"""reader for armv7 dyld_v1 shared caches as shipped with ios 5."""
from __future__ import annotations

import bisect
import struct
from dataclasses import dataclass, field

from .errors import FormatError

MH_MAGIC = 0xFEEDFACE
LC_SEGMENT = 0x1
S_CSTRING_LITERALS = 0x2
SECTION_TYPE = 0xFF


@dataclass(frozen=True)
class Mapping:
    address: int
    size: int
    file_offset: int
    max_prot: int
    init_prot: int


@dataclass
class Section:
    segment: str
    name: str
    address: int
    size: int
    flags: int
    reserved1: int
    reserved2: int
    header_offset: int  # cache file offset of the section_t, used to patch it

    @property
    def kind(self) -> int:
        return self.flags & SECTION_TYPE


@dataclass
class Segment:
    name: str
    vmaddr: int
    vmsize: int
    fileoff: int
    filesize: int
    maxprot: int
    initprot: int
    flags: int
    sections: list[Section] = field(default_factory=list)


@dataclass
class LoadCommand:
    cmd: int
    offset: int  # cache file offset
    size: int


@dataclass
class Image:
    path: str
    address: int
    header_offset: int
    flags: int
    ncmds: int
    sizeofcmds: int
    commands: list[LoadCommand]
    segments: list[Segment]

    def segment(self, name: str) -> Segment:
        for seg in self.segments:
            if seg.name == name:
                return seg
        raise FormatError(f"{self.path} has no {name} segment")

    def command(self, *cmds: int) -> LoadCommand | None:
        for lc in self.commands:
            if lc.cmd in cmds:
                return lc
        return None

    def contains(self, address: int) -> bool:
        return any(s.vmaddr <= address < s.vmaddr + s.vmsize for s in self.segments if s.name != "__LINKEDIT")


def _name(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("ascii", errors="replace")


class DyldCache:
    def __init__(self, data: bytes) -> None:
        if not data.startswith(b"dyld_v1") or b"armv7" not in data[:16]:
            raise FormatError("not an armv7 dyld_v1 cache")
        self.data = data
        map_off, map_count, img_off, img_count = struct.unpack("<IIII", data[16:32])
        self.slide_info_offset, self.slide_info_size = struct.unpack("<QQ", data[56:72])
        self.mappings = [Mapping(*struct.unpack("<QQQII", data[map_off + 32 * i : map_off + 32 * i + 32]))
                         for i in range(map_count)]
        self.image_addresses: dict[str, int] = {}
        for i in range(img_count):
            addr, _mtime, _inode, path_off, _pad = struct.unpack("<QQQII", data[img_off + 32 * i : img_off + 32 * i + 32])
            self.image_addresses.setdefault(self.cstring_at(path_off).decode(), addr)
        self._images: dict[str, Image] = {}
        self._sections: list[Section] | None = None
        self._section_starts: list[int] = []
        self._slide = self._load_slide_info()

    def u32(self, offset: int) -> int:
        return struct.unpack("<I", self.data[offset : offset + 4])[0]

    def cstring_at(self, offset: int) -> bytes:
        end = self.data.find(b"\0", offset)
        if end < 0:
            raise FormatError(f"unterminated string at {offset:#x}")
        return self.data[offset:end]

    def offset_of(self, address: int) -> int:
        for m in self.mappings:
            if m.address <= address < m.address + m.size:
                return address - m.address + m.file_offset
        raise FormatError(f"address {address:#x} is not mapped by the cache")

    def maybe_offset_of(self, address: int) -> int | None:
        try:
            return self.offset_of(address)
        except FormatError:
            return None

    def read_addr(self, address: int, length: int) -> bytes:
        off = self.offset_of(address)
        return self.data[off : off + length]

    def image(self, path: str) -> Image:
        cached = self._images.get(path)
        if cached is not None:
            return cached
        if path not in self.image_addresses:
            raise FormatError(f"{path} is not in the cache")
        address = self.image_addresses[path]
        hoff = self.offset_of(address)
        magic, _cpu, _sub, _ftype, ncmds, sizeofcmds, flags = struct.unpack("<IiiIIII", self.data[hoff : hoff + 28])
        if magic != MH_MAGIC:
            raise FormatError(f"{path} has bad mach-o magic {magic:#x}")
        commands = []
        segments = []
        p = hoff + 28
        for _ in range(ncmds):
            cmd, size = struct.unpack("<II", self.data[p : p + 8])
            if size < 8 or p + size > hoff + 28 + sizeofcmds:
                raise FormatError(f"{path} has a malformed load command at {p:#x}")
            commands.append(LoadCommand(cmd, p, size))
            if cmd == LC_SEGMENT:
                vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, sflags = struct.unpack(
                    "<IIIIiiII", self.data[p + 24 : p + 56])
                seg = Segment(_name(self.data[p + 8 : p + 24]), vmaddr, vmsize, fileoff, filesize, maxprot, initprot, sflags)
                for s in range(nsects):
                    sp = p + 56 + 68 * s
                    addr, ssize, _off, _align, _reloff, _nreloc, sf, r1, r2 = struct.unpack("<IIIIIIIII", self.data[sp + 32 : sp + 68])
                    seg.sections.append(Section(_name(self.data[sp + 16 : sp + 32]), _name(self.data[sp : sp + 16]),
                                                addr, ssize, sf, r1, r2, sp))
                segments.append(seg)
            p += size
        img = Image(path, address, hoff, flags, ncmds, sizeofcmds, commands, segments)
        self._images[path] = img
        return img

    def all_sections(self) -> list[Section]:
        if self._sections is None:
            sections = []
            for path in self.image_addresses:
                for seg in self.image(path).segments:
                    sections.extend(s for s in seg.sections if s.size)
            sections.sort(key=lambda s: s.address)
            self._sections = sections
            self._section_starts = [s.address for s in sections]
        return self._sections

    def section_at(self, address: int) -> Section | None:
        # sections of different images never overlap, so the nearest start at or below is the only candidate
        sections = self.all_sections()
        i = bisect.bisect_right(self._section_starts, address) - 1
        if i >= 0 and address < sections[i].address + sections[i].size:
            return sections[i]
        return None

    def is_cstring(self, address: int) -> bool:
        """true when an address starts a nul terminated string inside a string section of some image."""
        s = self.section_at(address)
        if s is None or s.segment != "__TEXT":
            return False
        if s.kind != S_CSTRING_LITERALS and s.name not in ("__objc_methname", "__objc_classname", "__objc_methtype"):
            return False
        off = self.offset_of(address)
        if off > 0 and self.data[off - 1] != 0:
            return False
        end = self.data.find(b"\0", off, off + 4096)
        return end >= 0 and end < self.offset_of(s.address) + s.size

    def _load_slide_info(self) -> tuple[int, list[int], int, int] | None:
        if not self.slide_info_size:
            return None
        base = self.slide_info_offset
        version, toc_off, toc_count, entries_off, entries_count, entries_size = struct.unpack(
            "<6I", self.data[base : base + 24])
        if version != 1:
            raise FormatError(f"unsupported slide info version {version}")
        toc = list(struct.unpack(f"<{toc_count}H", self.data[base + toc_off : base + toc_off + 2 * toc_count]))
        return base + entries_off, toc, entries_size, entries_count

    def data_mapping(self) -> Mapping:
        writable = [m for m in self.mappings if m.init_prot & 2]
        if len(writable) != 1:
            raise FormatError("expected exactly one writable cache mapping")
        return writable[0]

    def is_slid_pointer(self, address: int) -> bool:
        """slide info marks every word in the writable mapping that holds a pointer into the cache."""
        if self._slide is None:
            raise FormatError("cache has no slide info")
        entries_base, toc, entries_size, entries_count = self._slide
        m = self.data_mapping()
        if not m.address <= address < m.address + m.size or address & 3:
            return False
        rel = address - m.address
        page, within = divmod(rel, 4096)
        if page >= len(toc) or toc[page] >= entries_count:
            return False
        word = within // 4
        bitmap = entries_base + toc[page] * entries_size
        return bool(self.data[bitmap + word // 8] & (1 << (word % 8)))
