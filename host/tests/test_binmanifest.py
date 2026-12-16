"""the binary manifest the device parses must carry exactly what the json manifest says."""
from __future__ import annotations

import unittest

from spiral_host import binmanifest
from spiral_host.errors import FormatError

from . import synth

SAMPLE = {
    "source": {"size": 1000, "sha1": "ab" * 20, "url": "https://example.invalid/x.ipsw"},
    "member": {"data_offset": 10, "compressed_size": 900, "size": 5000, "stream_end": 4096},
    "filevault": {"key": synth.TEST_KEY, "blocksize": 4096, "data_offset": 0, "data_size": 4096, "chunks": [[0, 1]]},
    "udif": {"chunks": [[0x80000005, 0, 4, 0, 100], [0, 4, 2, 100, 0]]},
    "volume": {"offset": 0},
    "entries": [
        {"path": "/a", "type": "dir", "mode": 0o755, "uid": 0, "gid": 0},
        {"path": "/a/f", "type": "file", "mode": 0o644, "uid": 0, "gid": 80, "size": 3, "sha256": "11" * 32,
         "source": {"kind": "ranges", "ranges": [[0, 3]]}},
        {"path": "/a/z", "type": "file", "mode": 0o644, "uid": 0, "gid": 0, "size": 9, "sha256": "22" * 32,
         "source": {"kind": "decmpfs", "xattr": [[10, 30]], "rsrc": [[50, 60], [200, 7]]}},
        {"path": "/a/i", "type": "file", "mode": 0o644, "uid": 0, "gid": 0, "size": 9, "sha256": "33" * 32,
         "source": {"kind": "decmpfs", "xattr": [[10, 30]]}},
        {"path": "/a/l", "type": "symlink", "mode": 0o755, "uid": 0, "gid": 0, "size": 1, "sha256": "44" * 32,
         "target": {"kind": "ranges", "ranges": [[3, 1]]}},
        {"path": "/a/x", "type": "file", "mode": 0o755, "uid": 0, "gid": 0, "size": 6, "sha256": "55" * 32,
         "source": {"kind": "recipe", "ops": [["c", 5, 2], ["l", "00ff10ab"]]}, "post": ["ldid-sign"]},
    ],
}


class BinManifestTest(unittest.TestCase):
    def test_round_trip(self):
        decoded = binmanifest.decode(binmanifest.encode(SAMPLE))
        self.assertEqual(decoded["entries"], SAMPLE["entries"])
        self.assertEqual(decoded["udif"], SAMPLE["udif"])
        self.assertEqual(decoded["filevault"]["chunks"], [[0, 1]])
        self.assertEqual(decoded["filevault"]["key"], synth.TEST_KEY)

    def test_checksum_catches_any_flip(self):
        blob = bytearray(binmanifest.encode(SAMPLE))
        for at in range(0, len(blob) - 32, 7):
            blob[at] ^= 0x40
            with self.assertRaises(FormatError):
                binmanifest.decode(bytes(blob))
            blob[at] ^= 0x40

    def test_rejects_short_key(self):
        bad = dict(SAMPLE, filevault=dict(SAMPLE["filevault"], key="00" * 10))
        with self.assertRaises(FormatError):
            binmanifest.encode(bad)


if __name__ == "__main__":
    unittest.main()
