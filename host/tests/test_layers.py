"""unit tests for each container layer, using synthetic inputs only."""
from __future__ import annotations

import io
import os
import unittest
import zipfile
import zlib

from spiral_host import decmpfs, filevault, simulate, udif
from spiral_host.errors import FormatError
from spiral_host.ranges import merge
from spiral_host.recipe import Recipe, read_sleb, read_uleb, sleb128, uleb128

from . import synth


class RangesTest(unittest.TestCase):
    def test_merge_overlapping_and_adjacent(self):
        self.assertEqual(merge([(10, 5), (0, 4), (4, 2), (12, 10), (40, 0)]), [(0, 6), (10, 12)])

    def test_merge_empty(self):
        self.assertEqual(merge([]), [])


class RecipeTest(unittest.TestCase):
    def setUp(self):
        self.source = bytes(range(256)) * 4

    def read(self, off, n):
        return self.source[off : off + n]

    def test_adjacent_ops_collapse(self):
        r = Recipe()
        r.copy(10, 5)
        r.copy(15, 5)
        r.lit(b"a")
        r.lit(b"b")
        self.assertEqual(r.ops, [("copy", 10, 10), ("lit", b"ab")])
        self.assertEqual(r.materialize(self.read), self.source[10:20] + b"ab")

    def test_copy_patched(self):
        r = Recipe()
        r.copy_patched(100, 16, {0: b"\xaa", 8: b"\xbb\xcc"})
        expected = bytearray(self.source[100:116])
        expected[0] = 0xAA
        expected[8:10] = b"\xbb\xcc"
        self.assertEqual(r.materialize(self.read), bytes(expected))

    def test_copy_patched_rejects_overlap(self):
        with self.assertRaises(FormatError):
            Recipe().copy_patched(0, 8, {0: b"1234", 2: b"56"})

    def test_pad_backwards_rejected(self):
        r = Recipe()
        r.lit(b"12345")
        with self.assertRaises(FormatError):
            r.pad_to(3)

    def test_leb_round_trip(self):
        for value in (0, 1, 63, 64, 127, 128, 300, 2 ** 32 - 1, 2 ** 40):
            self.assertEqual(read_uleb(uleb128(value), 0), (value, len(uleb128(value))))
        for value in (0, 1, -1, 63, -64, 64, -65, 1000, -1000, 2 ** 31, -(2 ** 31)):
            self.assertEqual(read_sleb(sleb128(value), 0)[0], value)


class FileVaultTest(unittest.TestCase):
    def test_round_trip_and_chunk_tracking(self):
        plain = os.urandom(3 * 4096 + 123)
        image = synth.filevault_image(plain)
        reader = filevault.FileVaultReader(io.BytesIO(image), synth.TEST_KEY)
        self.assertEqual(reader.size, len(plain))
        self.assertEqual(reader.read(0, len(plain)), plain)
        reader.chunks_used.clear()
        self.assertEqual(reader.read(4090, 10), plain[4090:4100])
        self.assertEqual(reader.chunks_used, {0, 1})

    def test_rejects_bad_key_and_magic(self):
        with self.assertRaises(FormatError):
            filevault.split_key("abcd")
        with self.assertRaises(FormatError):
            filevault.parse_header(b"x" * 72)

    def test_rejects_out_of_range_read(self):
        reader = filevault.FileVaultReader(io.BytesIO(synth.filevault_image(b"a" * 100)), synth.TEST_KEY)
        with self.assertRaises(FormatError):
            reader.read(90, 20)


class UdifTest(unittest.TestCase):
    def test_reads_across_chunks_and_zero_tail(self):
        sectors = os.urandom(512 * 10)
        reader = udif.UdifReader(synth.BytesSource(synth.udif_image(sectors)))
        self.assertEqual(reader.size, 512 * 12)
        self.assertEqual(reader.read(0, len(sectors)), sectors)
        self.assertEqual(reader.read(512 * 3 + 7, 600), sectors[512 * 3 + 7 : 512 * 3 + 607])
        self.assertEqual(reader.read(512 * 10, 1024), bytes(1024))
        self.assertEqual(reader.chunks_for(0, 512 * 5), [0, 1])

    def test_rejects_missing_koly(self):
        with self.assertRaises(FormatError):
            udif.UdifReader(synth.BytesSource(bytes(2048)))


class DecmpfsTest(unittest.TestCase):
    def test_inline_zlib_and_raw(self):
        payload = b"hello spiral " * 20
        self.assertEqual(decmpfs.decode_inline(synth.decmpfs_inline(payload)), payload)
        self.assertEqual(decmpfs.decode_inline(synth.decmpfs_inline(payload, raw=True)), payload)

    def test_resource_multi_block(self):
        payload = os.urandom(150_000)
        xattr, rsrc = synth.decmpfs_resource(payload)
        self.assertEqual(decmpfs.decode_resource(xattr, rsrc), payload)

    def test_size_mismatch_rejected(self):
        bad = bytearray(synth.decmpfs_inline(b"abc"))
        bad[8] = 9
        with self.assertRaises(FormatError):
            decmpfs.decode_inline(bytes(bad))

    def test_bad_magic_rejected(self):
        with self.assertRaises(FormatError):
            decmpfs.parse_header(bytes(16))


class StreamTest(unittest.TestCase):
    """the device pipeline keeps exactly the wanted chunks from a forward only inflate."""

    def test_stream_keeps_wanted_chunks(self):
        plain = os.urandom(8 * 4096)
        image = synth.filevault_image(plain)
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("pad.bin", b"x" * 1000)
            zf.writestr("rootfs.dmg", image)
        zip_bytes = buf.getvalue()
        from spiral_host.zipmember import member_info
        import tempfile
        with tempfile.NamedTemporaryFile(suffix=".zip") as tmp:
            tmp.write(zip_bytes)
            tmp.flush()
            info = member_info(tmp.name, "rootfs.dmg")
        manifest = {
            "member": {"method": 8, "data_offset": info.data_offset, "compressed_size": info.compressed_size,
                       "stream_end": 4096 + 6 * 4096},
            "filevault": {"key": synth.TEST_KEY, "blocksize": 4096, "data_offset": 4096, "chunks": [[1, 2], [5, 1]]},
        }
        kept = simulate.stream_chunks(io.BytesIO(zip_bytes), manifest)
        self.assertEqual(sorted(kept), [1, 2, 5])
        for i in (1, 2, 5):
            self.assertEqual(kept[i], plain[i * 4096 : (i + 1) * 4096])

    def test_stream_detects_missing_chunk(self):
        # a truncated download must fail loudly instead of installing partial files
        image = synth.filevault_image(os.urandom(4 * 4096))
        raw = zlib.compressobj(9, zlib.DEFLATED, -15)
        deflated = raw.compress(image) + raw.flush()
        manifest = {
            "member": {"method": 8, "data_offset": 0, "compressed_size": len(deflated), "stream_end": 4096 * 20},
            "filevault": {"key": synth.TEST_KEY, "blocksize": 4096, "data_offset": 4096, "chunks": [[3, 1], [9, 1]]},
        }
        with self.assertRaises(FormatError):
            simulate.stream_chunks(io.BytesIO(deflated), manifest)

    def test_stream_rejects_stored_member(self):
        manifest = {"member": {"method": 0, "data_offset": 0, "compressed_size": 0, "stream_end": 0},
                    "filevault": {"key": synth.TEST_KEY, "blocksize": 4096, "data_offset": 4096, "chunks": []}}
        with self.assertRaises(FormatError):
            simulate.stream_chunks(io.BytesIO(b""), manifest)


if __name__ == "__main__":
    unittest.main()
