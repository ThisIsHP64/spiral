"""command line entry: python3 -m spiral_host build|verify ..."""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

from . import binmanifest, manifest, simulate
from .errors import FormatError


def _read_key(path: Path) -> str:
    key = "".join(path.read_text().split())
    if len(key) != 72:
        raise FormatError(f"{path} should hold a 72 hex character rootfs key")
    return key


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="spiral_host")
    sub = parser.add_subparsers(dest="command", required=True)

    b = sub.add_parser("build", help="generate the installer manifest from a 4s ipsw")
    b.add_argument("--ipsw", type=Path, required=True)
    b.add_argument("--key-file", type=Path, required=True)
    b.add_argument("--work", type=Path, required=True, help="scratch directory for the extracted rootfs dmg")
    b.add_argument("--out", type=Path, required=True)
    b.add_argument("--out-bin", type=Path, help="also write the binary manifest the device parses")

    v = sub.add_parser("verify", help="rebuild every entry from the manifest the way the device will")
    v.add_argument("--ipsw", type=Path, required=True)
    v.add_argument("--manifest", type=Path, required=True)
    v.add_argument("--extract-to", type=Path, help="also write rebuilt files here (local inspection only)")

    args = parser.parse_args(argv)
    started = time.time()
    try:
        if args.command == "build":
            result = manifest.build(args.ipsw, _read_key(args.key_file), args.work)
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(result, separators=(",", ":")))
            if args.out_bin:
                args.out_bin.parent.mkdir(parents=True, exist_ok=True)
                args.out_bin.write_bytes(binmanifest.encode(result))
            print(json.dumps(result["stats"]), f"stream_end={result['member']['stream_end']}")
        else:
            data = json.loads(args.manifest.read_text())
            print(json.dumps(simulate.verify(args.ipsw, data, args.extract_to)))
    except (FormatError, OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"done in {time.time() - started:.1f}s", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
