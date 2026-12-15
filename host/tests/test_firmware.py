"""integration tests against the real 4s 9b206 ipsw; skipped when the firmware is not present.

set SPIRAL_IPSW, SPIRAL_KEY_FILE and SPIRAL_WORK to override the default locations.
the work directory receives the extracted rootfs dmg (about 790 MB) and is reused.
"""
from __future__ import annotations

import hashlib
import os
import re
import struct
import tempfile
import unittest
from pathlib import Path

from spiral_host import decmpfs, manifest, payload, simulate
from spiral_host.dyldcache import DyldCache
from spiral_host.extract import extract_image

ROOT = Path(__file__).resolve().parents[2]
IPSW = Path(os.environ.get("SPIRAL_IPSW", ROOT / "assets/firmware/iPhone4,1_5.1.1_9B206_Restore.ipsw"))
KEY_FILE = Path(os.environ.get("SPIRAL_KEY_FILE", ROOT / "assets/firmware/keys.txt"))
WORK = Path(os.environ.get("SPIRAL_WORK", Path(tempfile.gettempdir()) / "spiral-work"))

SB_IMAGE = "/System/Library/Assistant/UIPlugins/SpringBoard.assistantUIBundle/SpringBoard"
# printable runs a recipe may legitimately generate: our own section header and opcode bytes
ALLOWED_LITERAL_RUNS = {b"__DATA", b"__cache_strs"}


@unittest.skipUnless(IPSW.is_file() and KEY_FILE.is_file(), "4s 9b206 ipsw and key not available")
class FirmwareTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.key = "".join(KEY_FILE.read_text().split())
        cls.opened = manifest.open_rootfs(IPSW, cls.key, WORK)
        cls.vol = cls.opened.volume
        cache_entry = cls.vol.lookup(payload.CACHE_PATH)
        cls.cache = DyldCache(cls.vol.read_spans(cls.vol.data_spans(cache_entry)))
        cls.manifest = manifest.build(IPSW, cls.key, WORK)

    def test_volume_is_the_expected_build(self):
        plist = manifest.file_bytes(self.vol, self.vol.lookup("/System/Library/CoreServices/SystemVersion.plist"))
        self.assertIn(b"9B206", plist)

    def test_siri_capability_present_in_source(self):
        n94 = manifest.file_bytes(self.vol, self.vol.lookup("/System/Library/CoreServices/SpringBoard.app/N94AP.plist"))
        self.assertIn(b"assistant", n94)

    def test_type4_binaries_decode_to_macho(self):
        for path in ("/System/Library/PrivateFrameworks/AssistantServices.framework/assistantd",
                     "/System/Library/Assistant/Plugins/Phone.assistantBundle/Phone"):
            entry = self.vol.lookup(path)
            header = decmpfs.parse_header(self.vol.xattr(entry.cnid, decmpfs.XATTR_NAME))
            self.assertEqual(header.kind, decmpfs.TYPE_RESOURCE)
            data = manifest.file_bytes(self.vol, entry)
            self.assertEqual(struct.unpack("<I", data[:4])[0], 0xFEEDFACE, path)
            self.assertEqual(len(data), header.size)

    def test_extracted_image_structure(self):
        result = extract_image(self.cache, SB_IMAGE)
        out = result.recipe.materialize(lambda o, n: self.cache.data[o : o + n])
        magic, _cpu, _sub, ftype, ncmds, _size, flags = struct.unpack("<IiiIIII", out[:28])
        self.assertEqual(magic, 0xFEEDFACE)
        self.assertEqual(ftype, 6)
        self.assertEqual(flags & 0x80000030, 0, "cache only header flags must be cleared")
        self.assertGreater(len(result.rebases), 0)
        self.assertGreater(len(result.binds), 0)
        img = self.cache.image(SB_IMAGE)
        text, data = img.segment("__TEXT"), img.segment("__DATA")
        # text to data distance must survive extraction because code reaches data pc relatively
        p = 28
        seg_addrs = {}
        for _ in range(ncmds):
            cmd, size = struct.unpack("<II", out[p : p + 8])
            if cmd == 1:
                seg_addrs[out[p + 8 : p + 24].split(b"\0")[0]] = struct.unpack("<I", out[p + 24 : p + 28])[0]
            p += size
        self.assertEqual(seg_addrs[b"__DATA"] - seg_addrs[b"__TEXT"], data.vmaddr - text.vmaddr)

    def test_recipe_literals_hold_no_firmware_strings(self):
        result = extract_image(self.cache, SB_IMAGE)
        literal = b"".join(op[1] for op in result.recipe.ops if op[0] == "lit")
        runs = set(re.findall(rb"[A-Za-z_]{6,}", literal))
        self.assertLessEqual(runs, ALLOWED_LITERAL_RUNS)

    def test_manifest_covers_every_payload_path(self):
        paths = {e["path"] for e in self.manifest["entries"]}
        for tree in payload.TREES:
            self.assertIn(tree, paths)
        for path in payload.FILES + payload.CACHE_IMAGES:
            self.assertIn(path, paths)
        self.assertIn("/System/Library/PrivateFrameworks/AssistantServices.framework/assistantd", paths)

    def test_manifest_holds_no_file_content(self):
        for e in self.manifest["entries"]:
            src = e.get("source") or e.get("target")
            if src and src["kind"] != "recipe":
                self.assertNotIn("data", src)

    def test_device_pipeline_rebuilds_every_entry(self):
        stats = simulate.verify(IPSW, self.manifest)
        files = sum(1 for e in self.manifest["entries"] if e["type"] in ("file", "symlink"))
        self.assertEqual(stats["checked"], files)

    def test_manifest_is_deterministic(self):
        again = manifest.build(IPSW, self.key, WORK)
        digest = lambda m: hashlib.sha256(repr(m).encode()).hexdigest()
        self.assertEqual(digest(again), digest(self.manifest))


if __name__ == "__main__":
    unittest.main()
