"""rebuilds one image from an ios 5 armv7 dyld cache as a standalone dylib recipe.

the cache builder optimizes images in ways that only hold inside that exact cache:
rebase info is stripped, imports are prebound, selector strings are uniqued into
other images and objc metadata is marked as preoptimized. this module undoes all
of that so the image can load next to a different device's cache:

- the base moves to 0 while the text to data distance stays the same, because code
  reaches __DATA pc relatively and the split segment info needed to move it is gone
- rebase opcodes are regenerated from the cache's slide info
- lazy binds become regular binds, so prebound lazy pointers are never trusted
- pointers to strings in other images are retargeted at copies in a new section
- the objc preoptimized flags are cleared so the runtime registers selectors again
"""
from __future__ import annotations

import struct
from dataclasses import dataclass

from .dyldcache import DyldCache, Image, Section, Segment
from .errors import FormatError
from .recipe import Recipe, read_sleb, read_uleb, sleb128, uleb128

PAGE = 0x1000

LC_SEGMENT = 0x1
LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB
LC_CODE_SIGNATURE = 0x1D
LC_SEGMENT_SPLIT_INFO = 0x1E
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = 0x80000022
LC_FUNCTION_STARTS = 0x26
LC_DATA_IN_CODE = 0x29
LC_DYLIB_CODE_SIGN_DRS = 0x2B
DROPPED_COMMANDS = (LC_CODE_SIGNATURE, LC_SEGMENT_SPLIT_INFO, LC_DYLIB_CODE_SIGN_DRS)

MH_DYLIB_IN_CACHE = 0x80000000
MH_PREBOUND = 0x10
# a split segment image may have its segments slid independently, which would break pc relative data access
MH_SPLIT_SEGS = 0x20
CACHE_ONLY_FLAGS = MH_DYLIB_IN_CACHE | MH_PREBOUND | MH_SPLIT_SEGS
OBJC_IMAGE_OPTIMIZED_BY_DYLD = 1 << 3
METHOD_LIST_FLAG_MASK = 0x3

ZEROFILL_TYPES = (0x1, 0xC, 0x12)

BIND_TYPE_POINTER = 1
REBASE_TYPE_POINTER = 1

NEW_SECTION_NAME = b"__cache_strs"
SECTION_HEADER_SIZE = 68
NLIST_SIZE = 12
N_STAB = 0xE0


@dataclass(frozen=True)
class Bind:
    segment: int
    offset: int
    ordinal: int
    name_offset: int  # cache file offset of the symbol name
    name_length: int
    flags: int
    kind: int
    addend: int


@dataclass
class ExtractResult:
    recipe: Recipe
    rebases: list[tuple[int, int]]  # (segment index, offset)
    binds: list[Bind]
    pooled_strings: int
    method_lists: int


def _align(value: int, alignment: int) -> int:
    return -(-value // alignment) * alignment


def parse_binds(cache: DyldCache, offset: int, size: int, lazy: bool) -> list[Bind]:
    data = cache.data[offset : offset + size]
    binds: list[Bind] = []
    pos = 0
    seg = seg_off = 0
    ordinal = flags = addend = 0
    kind = BIND_TYPE_POINTER
    name_off = name_len = -1

    def emit() -> None:
        if name_off < 0:
            raise FormatError("bind before any symbol name")
        binds.append(Bind(seg, seg_off, ordinal, name_off, name_len, flags, kind, addend))

    while pos < len(data):
        byte = data[pos]
        pos += 1
        op, imm = byte & 0xF0, byte & 0x0F
        if op == 0x00:
            if not lazy:
                break
        elif op == 0x10:
            ordinal = imm
        elif op == 0x20:
            ordinal, pos = read_uleb(data, pos)
        elif op == 0x30:
            ordinal = (imm | 0xF0) - 0x100 if imm else 0
        elif op == 0x40:
            flags = imm
            end = data.index(b"\0", pos)
            name_off, name_len = offset + pos, end - pos
            pos = end + 1
        elif op == 0x50:
            kind = imm
        elif op == 0x60:
            addend, pos = read_sleb(data, pos)
        elif op == 0x70:
            seg = imm
            seg_off, pos = read_uleb(data, pos)
        elif op == 0x80:
            step, pos = read_uleb(data, pos)
            seg_off = (seg_off + step) & 0xFFFFFFFF
        elif op == 0x90:
            emit()
            seg_off += 4
        elif op == 0xA0:
            emit()
            step, pos = read_uleb(data, pos)
            seg_off = (seg_off + 4 + step) & 0xFFFFFFFF
        elif op == 0xB0:
            emit()
            seg_off += 4 + imm * 4
        elif op == 0xC0:
            count, pos = read_uleb(data, pos)
            skip, pos = read_uleb(data, pos)
            for _ in range(count):
                emit()
                seg_off += 4 + skip
        else:
            raise FormatError(f"unknown bind opcode {byte:#x}")
    return binds


def bind_stream(binds: list[Bind]) -> Recipe:
    out = Recipe()
    addend = 0
    for b in binds:
        if b.ordinal <= 0:
            out.lit(bytes([0x30 | (b.ordinal & 0x0F)]))
        elif b.ordinal <= 0x0F:
            out.lit(bytes([0x10 | b.ordinal]))
        else:
            out.lit(bytes([0x20]) + uleb128(b.ordinal))
        out.lit(bytes([0x40 | b.flags]))
        # symbol names come from the cache, never from the recipe
        out.copy(b.name_offset, b.name_length + 1)
        out.lit(bytes([0x50 | b.kind]))
        if b.addend != addend:
            out.lit(bytes([0x60]) + sleb128(b.addend))
            addend = b.addend
        out.lit(bytes([0x70 | b.segment]) + uleb128(b.offset) + bytes([0x90]))
    out.lit(b"\x00")
    return out


def rebase_stream(rebases: list[tuple[int, int]]) -> bytes:
    out = bytearray([0x10 | REBASE_TYPE_POINTER])
    for seg, off in sorted(rebases):
        out += bytes([0x20 | seg]) + uleb128(off) + bytes([0x51])
    out.append(0x00)
    return bytes(out)


class _Extractor:
    def __init__(self, cache: DyldCache, path: str) -> None:
        self.cache = cache
        self.image: Image = cache.image(path)
        segs = {s.name: s for s in self.image.segments}
        if set(segs) != {"__TEXT", "__DATA", "__LINKEDIT"} or [s.name for s in self.image.segments] != [
                "__TEXT", "__DATA", "__LINKEDIT"]:
            raise FormatError(f"{path}: expected exactly __TEXT, __DATA, __LINKEDIT in that order")
        self.text: Segment = segs["__TEXT"]
        self.data: Segment = segs["__DATA"]
        self.linkedit: Segment = segs["__LINKEDIT"]
        self.delta = -self.text.vmaddr
        if self.image.address != self.text.vmaddr:
            raise FormatError(f"{path}: header is not at the start of __TEXT")

    # pointer classification

    def owns(self, address: int) -> bool:
        return any(s.vmaddr <= address < s.vmaddr + s.vmsize for s in (self.text, self.data))

    def _u32(self, address: int) -> int:
        return self.cache.u32(self.cache.offset_of(address))

    def method_list_slots(self) -> set[int]:
        """addresses of method list entsize words, whose low bits carry the preoptimized flag."""
        slots: set[int] = set()

        def method_list(ptr: int) -> None:
            if ptr and self.owns(ptr):
                slots.add(ptr)

        def class_ro(cls: int) -> None:
            ro = self._u32(cls + 16) & ~3
            if self.owns(ro):
                method_list(self._u32(ro + 20))

        def sect(name: str) -> Section | None:
            return next((s for s in self.data.sections if s.name == name), None)

        classlist = sect("__objc_classlist")
        if classlist is not None:
            for a in range(classlist.address, classlist.address + classlist.size, 4):
                cls = self._u32(a)
                if not self.owns(cls):
                    continue
                class_ro(cls)
                meta = self._u32(cls)
                if self.owns(meta):
                    class_ro(meta)
        catlist = sect("__objc_catlist")
        if catlist is not None:
            for a in range(catlist.address, catlist.address + catlist.size, 4):
                cat = self._u32(a)
                if self.owns(cat):
                    method_list(self._u32(cat + 8))
                    method_list(self._u32(cat + 12))
        protolist = sect("__objc_protolist")
        if protolist is not None:
            for a in range(protolist.address, protolist.address + protolist.size, 4):
                proto = self._u32(a)
                if self.owns(proto):
                    for field_off in (12, 16, 20, 24):
                        method_list(self._u32(proto + field_off))
        return slots

    def run(self) -> ExtractResult:
        cache = self.cache
        img = self.image
        info_lc = img.command(LC_DYLD_INFO, LC_DYLD_INFO_ONLY)
        if info_lc is None:
            raise FormatError(f"{img.path} has no dyld info")
        (rebase_off, rebase_size, bind_off, bind_size, weak_off, weak_size, lazy_off, lazy_size,
         export_off, export_size) = struct.unpack("<10I", cache.data[info_lc.offset + 8 : info_lc.offset + 48])
        if weak_size:
            raise FormatError(f"{img.path} has weak binds, which this extractor does not rebuild")

        data_index = img.segments.index(self.data)
        binds = parse_binds(cache, bind_off, bind_size, lazy=False) + parse_binds(cache, lazy_off, lazy_size, lazy=True)
        bound: set[int] = set()
        for b in binds:
            if b.segment != data_index:
                raise FormatError(f"{img.path} binds into segment {b.segment}, only __DATA is supported")
            bound.add(self.data.vmaddr + b.offset)

        # string pool placed after the original data, inside an extended __DATA
        pool_rel = _align(self.data.vmsize, 4)
        pool_index: dict[int, int] = {}
        pool = Recipe()

        def pooled(target: int) -> int:
            if target not in pool_index:
                off = cache.offset_of(target)
                length = len(cache.cstring_at(off)) + 1
                pool_index[target] = pool.size
                pool.copy(off, length)
            return self.data.vmaddr + self.delta + pool_rel + pool_index[target]

        patches: dict[int, bytes] = {}
        rebases: list[tuple[int, int]] = []
        data_file_off = cache.offset_of(self.data.vmaddr)
        for rel in range(0, self.data.filesize, 4):
            address = self.data.vmaddr + rel
            if address in bound:
                patches[rel] = bytes(4)
                continue
            if not cache.is_slid_pointer(address):
                continue
            value = cache.u32(data_file_off + rel)
            if value == 0:
                continue
            if self.owns(value):
                patches[rel] = struct.pack("<I", value + self.delta)
            elif cache.is_cstring(value):
                patches[rel] = struct.pack("<I", pooled(value))
            else:
                target = cache.section_at(value)
                where = f"{target.segment},{target.name}" if target else "unmapped"
                raise FormatError(f"{img.path}: pointer at {address:#x} to {value:#x} ({where}) has no bind and is not a string")
            rebases.append((data_index, rel))

        method_lists = self.method_list_slots()
        for slot in method_lists:
            rel = slot - self.data.vmaddr
            entsize = cache.u32(data_file_off + rel)
            if entsize & METHOD_LIST_FLAG_MASK:
                patches[rel] = struct.pack("<I", entsize & ~METHOD_LIST_FLAG_MASK)

        imageinfo = next((s for s in self.data.sections if s.name == "__objc_imageinfo"), None)
        if imageinfo is not None:
            rel = imageinfo.address + 4 - self.data.vmaddr
            flags = cache.u32(data_file_off + rel)
            if flags & OBJC_IMAGE_OPTIMIZED_BY_DYLD:
                patches[rel] = struct.pack("<I", flags & ~OBJC_IMAGE_OPTIMIZED_BY_DYLD)

        # segment layout of the output file
        text_size = self.text.filesize
        data_fileoff = _align(text_size, PAGE)
        data_vmaddr = self.data.vmaddr + self.delta
        data_size = _align(pool_rel + pool.size, PAGE)
        linkedit_vmaddr = _align(data_vmaddr + data_size, PAGE)
        linkedit_fileoff = data_fileoff + data_size

        data_recipe = Recipe()
        data_recipe.copy_patched(data_file_off, self.data.filesize, patches)
        data_recipe.pad_to(pool_rel)
        data_recipe.extend(pool)
        data_recipe.pad_to(data_size)

        linkedit, offsets = self._linkedit(rebases, binds, export_off, export_size, linkedit_fileoff)

        layout = {
            "data_fileoff": data_fileoff, "data_vmaddr": data_vmaddr, "data_size": data_size,
            "linkedit_fileoff": linkedit_fileoff, "linkedit_vmaddr": linkedit_vmaddr,
            "linkedit_size": linkedit.size, "pool_rel": pool_rel, "pool_size": pool.size,
        }
        commands = self._load_commands(layout, offsets)
        first_section = min(s.address for s in self.text.sections) - self.text.vmaddr
        if commands.size > first_section:
            raise FormatError(f"{img.path}: rebuilt load commands ({commands.size}) overlap __text at {first_section}")

        out = Recipe()
        out.extend(commands)
        out.pad_to(first_section)
        out.copy(cache.offset_of(self.text.vmaddr) + first_section, text_size - first_section)
        out.pad_to(data_fileoff)
        out.extend(data_recipe)
        out.extend(linkedit)
        return ExtractResult(out, rebases, binds, len(pool_index), len(method_lists))

    def _linkedit(self, rebases, binds, export_off, export_size, base):
        cache = self.cache
        img = self.image
        le = Recipe()
        offsets: dict[str, tuple[int, int]] = {}

        def mark(name: str, start: int) -> None:
            offsets[name] = (base + start, le.size - start)

        start = le.size
        le.lit(rebase_stream(rebases))
        mark("rebase", start)
        le.align(4)

        start = le.size
        le.extend(bind_stream(binds))
        mark("bind", start)
        le.align(4)

        start = le.size
        le.copy(export_off, export_size)
        mark("export", start)
        le.align(4)

        for cmd, name in ((LC_FUNCTION_STARTS, "function_starts"), (LC_DATA_IN_CODE, "data_in_code")):
            lc = img.command(cmd)
            if lc is not None:
                dataoff, datasize = struct.unpack("<II", cache.data[lc.offset + 8 : lc.offset + 16])
                start = le.size
                le.copy(dataoff, datasize)
                mark(name, start)
                le.align(4)

        symtab = img.command(LC_SYMTAB)
        dysymtab = img.command(LC_DYSYMTAB)
        if symtab is None or dysymtab is None:
            raise FormatError(f"{img.path} lacks a symbol table")
        symoff, nsyms, stroff, _strsize = struct.unpack("<4I", cache.data[symtab.offset + 8 : symtab.offset + 24])
        dy = struct.unpack("<18I", cache.data[dysymtab.offset + 8 : dysymtab.offset + 80])
        if any(dy[i] for i in (7, 9, 11, 15, 17)):
            raise FormatError(f"{img.path} uses toc, module, external reference or relocation tables")
        indirect_off, nindirect = dy[12], dy[13]

        strings = Recipe()
        strings.lit(b" \0")
        nlists = bytearray()
        for i in range(nsyms):
            raw = cache.data[symoff + NLIST_SIZE * i : symoff + NLIST_SIZE * (i + 1)]
            n_strx, n_type, n_sect, n_desc, n_value = struct.unpack("<IBBhI", raw)
            name_off = stroff + n_strx
            new_strx = strings.size
            strings.copy(name_off, len(cache.cstring_at(name_off)) + 1)
            if n_sect and n_value and not n_type & N_STAB:
                n_value = (n_value + self.delta) & 0xFFFFFFFF
            nlists += struct.pack("<IBBhI", new_strx, n_type, n_sect, n_desc, n_value)

        start = le.size
        le.lit(bytes(nlists))
        mark("symtab", start)

        start = le.size
        le.copy(indirect_off, 4 * nindirect)
        mark("indirect", start)

        start = le.size
        le.extend(strings)
        le.align(4)
        mark("strtab", start)
        offsets["nsyms"] = (nsyms, 0)
        offsets["nindirect"] = (nindirect, 0)
        return le, offsets

    def _load_commands(self, layout, offsets) -> Recipe:
        cache = self.cache
        img = self.image
        out = Recipe()
        kept = [lc for lc in img.commands if lc.cmd not in DROPPED_COMMANDS]
        sizeofcmds = sum(lc.size for lc in kept) + SECTION_HEADER_SIZE
        flags = img.flags & ~CACHE_ONLY_FLAGS
        out.copy_patched(img.header_offset, 28, {16: struct.pack("<III", len(kept), sizeofcmds, flags)})

        for lc in kept:
            if lc.cmd == LC_SEGMENT:
                self._segment_command(out, lc, layout)
            elif lc.cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
                fields = struct.pack("<10I", *offsets["rebase"], *offsets["bind"], 0, 0, 0, 0, *offsets["export"])
                out.copy_patched(lc.offset, lc.size, {8: fields})
            elif lc.cmd == LC_SYMTAB:
                symoff = offsets["symtab"][0]
                stroff, strsize = offsets["strtab"]
                out.copy_patched(lc.offset, lc.size, {8: struct.pack("<4I", symoff, offsets["nsyms"][0], stroff, strsize)})
            elif lc.cmd == LC_DYSYMTAB:
                # the cache leaves stale offsets behind empty tables; tools reject offsets past the file end
                counts = struct.unpack("<6I", cache.data[lc.offset + 8 : lc.offset + 32])
                fields = struct.pack("<18I", *counts, 0, 0, 0, 0, 0, 0,
                                     offsets["indirect"][0], offsets["nindirect"][0], 0, 0, 0, 0)
                out.copy_patched(lc.offset, lc.size, {8: fields})
            elif lc.cmd == LC_FUNCTION_STARTS:
                out.copy_patched(lc.offset, lc.size, {8: struct.pack("<II", *offsets["function_starts"])})
            elif lc.cmd == LC_DATA_IN_CODE:
                out.copy_patched(lc.offset, lc.size, {8: struct.pack("<II", *offsets["data_in_code"])})
            else:
                out.copy(lc.offset, lc.size)
        return out

    def _segment_command(self, out: Recipe, lc, layout) -> None:
        cache = self.cache
        seg_name = cache.data[lc.offset + 8 : lc.offset + 24].split(b"\0", 1)[0].decode()
        seg = self.image.segment(seg_name)
        patches: dict[int, bytes] = {}
        extra = 0
        if seg is self.text:
            vmaddr, vmsize, fileoff, filesize = 0, seg.vmsize, 0, seg.filesize
            base_vm, base_file = seg.vmaddr, 0
        elif seg is self.data:
            vmaddr, vmsize = layout["data_vmaddr"], layout["data_size"]
            fileoff, filesize = layout["data_fileoff"], layout["data_size"]
            base_vm, base_file = seg.vmaddr, layout["data_fileoff"]
            extra = 1
        else:
            vmaddr, vmsize = layout["linkedit_vmaddr"], _align(layout["linkedit_size"], PAGE)
            fileoff, filesize = layout["linkedit_fileoff"], layout["linkedit_size"]
            base_vm, base_file = seg.vmaddr, layout["linkedit_fileoff"]
        if extra:
            patches[4] = struct.pack("<I", lc.size + SECTION_HEADER_SIZE)
        patches[24] = struct.pack("<IIII", vmaddr, vmsize, fileoff, filesize)
        if extra:
            patches[48] = struct.pack("<I", len(seg.sections) + 1)
        for i, sect in enumerate(seg.sections):
            rel = 56 + SECTION_HEADER_SIZE * i
            new_addr = sect.address + self.delta
            zerofill = sect.kind in ZEROFILL_TYPES
            offset = 0 if zerofill else base_file + (sect.address - base_vm)
            patches[rel + 32] = struct.pack("<I", new_addr)
            patches[rel + 40] = struct.pack("<I", offset)
            patches[rel + 48] = struct.pack("<II", 0, 0)
        out.copy_patched(lc.offset, lc.size, patches)
        if extra:
            pool_addr = layout["data_vmaddr"] + layout["pool_rel"]
            header = (NEW_SECTION_NAME.ljust(16, b"\0") + b"__DATA".ljust(16, b"\0")
                      + struct.pack("<IIIIIIIII", pool_addr, layout["pool_size"],
                                    layout["data_fileoff"] + layout["pool_rel"], 0, 0, 0, S_CSTRING_LITERALS_FLAG, 0, 0))
            out.lit(header)


S_CSTRING_LITERALS_FLAG = 0x2


def extract_image(cache: DyldCache, path: str) -> ExtractResult:
    return _Extractor(cache, path).run()
