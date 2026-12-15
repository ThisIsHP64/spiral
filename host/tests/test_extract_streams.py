"""bind and rebase opcode handling, independent of any real cache."""
from __future__ import annotations

import unittest

from spiral_host.extract import Bind, bind_stream, parse_binds, rebase_stream
from spiral_host.recipe import read_uleb


class FakeCache:
    def __init__(self, data: bytes) -> None:
        self.data = data


class BindStreamTest(unittest.TestCase):
    def _names_blob(self):
        return b"\0".join([b"_objc_msgSend", b"_OBJC_CLASS_$_UIView", b"_CFRelease"]) + b"\0"

    def test_generated_stream_parses_back(self):
        names = self._names_blob()
        binds = [
            Bind(1, 0x0, 2, 0, 13, 0, 1, 0),
            Bind(1, 0x18, 17, 14, 20, 1, 1, 0),
            Bind(1, 0x40, -1, 35, 10, 0, 1, 8),
            Bind(1, 0x44, 3, 0, 13, 0, 1, 0),
        ]
        recipe = bind_stream(binds)
        stream = recipe.materialize(lambda o, n: names[o : o + n])
        # placing the stream after the names lets parse_binds report name offsets in the same space
        cache = FakeCache(names + stream)
        parsed = parse_binds(cache, len(names), len(stream), lazy=False)
        self.assertEqual([(b.segment, b.offset, b.ordinal, b.flags, b.addend) for b in parsed],
                         [(b.segment, b.offset, b.ordinal, b.flags, b.addend) for b in binds])
        got_names = [cache.data[b.name_offset : b.name_offset + b.name_length] for b in parsed]
        self.assertEqual(got_names, [b"_objc_msgSend", b"_OBJC_CLASS_$_UIView", b"_CFRelease", b"_objc_msgSend"])

    def test_names_are_copied_never_literal(self):
        names = self._names_blob()
        recipe = bind_stream([Bind(1, 0, 1, 14, 20, 0, 1, 0)])
        literal = b"".join(op[1] for op in recipe.ops if op[0] == "lit")
        self.assertNotIn(b"UIView", literal)

    def test_lazy_stream_with_separators(self):
        # two lazy entries, each closed by a done opcode, as ld emits them
        names = b"_a\0_b\0"
        stream = (bytes([0x72]) + b"\x00" + bytes([0x11, 0x40]) + b"_a\0" + bytes([0x90, 0x00])
                  + bytes([0x72]) + b"\x04" + bytes([0x12, 0x40]) + b"_b\0" + bytes([0x90, 0x00]))
        cache = FakeCache(names + stream)
        parsed = parse_binds(cache, len(names), len(stream), lazy=True)
        self.assertEqual([(b.segment, b.offset, b.ordinal) for b in parsed], [(2, 0, 1), (2, 4, 2)])

    def test_repeat_opcode(self):
        stream = bytes([0x11, 0x40]) + b"_x\0" + bytes([0x71]) + b"\x10" + bytes([0xC0, 0x03, 0x04, 0x00])
        parsed = parse_binds(FakeCache(stream), 0, len(stream), lazy=False)
        self.assertEqual([b.offset for b in parsed], [0x10, 0x18, 0x20])


class RebaseStreamTest(unittest.TestCase):
    def test_every_location_is_encoded_once(self):
        locations = [(1, 0x58), (1, 0x5C), (1, 0x1000), (1, 0x4)]
        stream = rebase_stream(locations)
        self.assertEqual(stream[0], 0x11)
        self.assertEqual(stream[-1], 0x00)
        pos = 1
        decoded = []
        while stream[pos] != 0x00:
            seg = stream[pos] & 0x0F
            off, pos = read_uleb(stream, pos + 1)
            self.assertEqual(stream[pos], 0x51)
            pos += 1
            decoded.append((seg, off))
        self.assertEqual(decoded, sorted(locations))


if __name__ == "__main__":
    unittest.main()
