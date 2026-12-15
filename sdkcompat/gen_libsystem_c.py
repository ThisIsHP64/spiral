#!/usr/bin/env python3
"""generate an ios 5 compatible libsystem_c stub from an installed theos sdk.

the theos tbd v1 stubs omit routines that later ios versions re-export from
libsystem_platform under renamed symbols. on ios 5 those routines are exported
directly by libsystem_c, so the generated stub is the sdk's own libsystem_c
stub plus one extra armv7 export block naming them.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

# aliases of other platform routines that never appear as __platform_<name>
EXTRA_ALIASES = ("memcpy", "bcmp")

SYMBOL_RE = re.compile(r"[\s,\[](_[A-Za-z0-9_$.]+)(?=[\s,\]])")


def exported_symbols(lib_dir: Path) -> set[str]:
    found: set[str] = set()
    for tbd in lib_dir.rglob("*.tbd"):
        found.update(SYMBOL_RE.findall(tbd.read_text(errors="replace")))
    return found


def missing_symbols(sdk: Path) -> list[str]:
    lib_dir = sdk / "usr" / "lib"
    platform = (lib_dir / "system" / "libsystem_platform.tbd").read_text()
    routed = set(re.findall(r"__platform_([a-z0-9_]+)", platform))
    routed.update(EXTRA_ALIASES)
    present = exported_symbols(lib_dir)
    return sorted(f"_{name}" for name in routed if f"_{name}" not in present)


def build_stub(sdk: Path, symbols: list[str]) -> str:
    source = (sdk / "usr" / "lib" / "system" / "libsystem_c.tbd").read_text()
    if "\nexports:\n" not in source:
        raise ValueError("unexpected libsystem_c.tbd layout: no top level exports key")
    listed = ", ".join(symbols)
    block = f"exports:\n  - archs:              [ armv7 ]\n    symbols:            [ {listed} ]\n"
    return source.replace("\nexports:\n", "\n" + block, 1)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path, help="path to an iPhoneOS*.sdk directory")
    parser.add_argument("out_dir", type=Path, help="directory to write libsystem_c_ios5.tbd into")
    args = parser.parse_args()

    if not (args.sdk / "usr" / "lib" / "system" / "libsystem_c.tbd").is_file():
        print(f"error: {args.sdk} does not look like an ios sdk", file=sys.stderr)
        return 1
    try:
        symbols = missing_symbols(args.sdk)
        stub = build_stub(args.sdk, symbols)
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    args.out_dir.mkdir(parents=True, exist_ok=True)
    out = args.out_dir / "libsystem_c_ios5.tbd"
    out.write_text(stub)
    print(f"wrote {out} with {len(symbols)} added symbols: {' '.join(symbols)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
