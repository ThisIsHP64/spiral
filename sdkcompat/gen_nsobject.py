#!/usr/bin/env python3
"""generate stubs that bind NSObject to corefoundation, where ios 5 exports it.

ios 6 moved the NSObject class from corefoundation into libobjc, and every sdk theos
ships describes the newer layout. a binary linked against it asks libobjc for
_OBJC_CLASS_$_NSObject and fails to load on ios 5 with "symbol not found". this writes
two stubs that shadow the sdk's own during linking:

  out/libobjc.tbd                                  the sdk libobjc stub without NSObject
  out/CoreFoundation.framework/CoreFoundation.tbd  the sdk corefoundation stub plus NSObject
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

LIBOBJC = Path("usr/lib/libobjc.tbd")
COREFOUNDATION = Path("System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd")
TOP_EXPORTS = "\nexports:\n"


def strip_nsobject(source: str) -> str:
    """drops NSObject from every objc class and ivar list, leaving all other exports intact."""
    out, removed = re.subn(r"(?<=[\[\s,])_NSObject(\.isa)?\s*,\s*", "", source)
    if removed == 0:
        raise ValueError("libobjc.tbd does not list NSObject, so this sdk needs no fix")
    if re.search(r"[\[\s,]_NSObject(\.isa)?[\s,\]]", out):
        raise ValueError("NSObject left in libobjc.tbd in a position this script does not handle")
    return out


def add_nsobject(source: str) -> str:
    if TOP_EXPORTS not in source:
        raise ValueError("unexpected CoreFoundation.tbd layout: no top level exports key")
    block = ("exports:\n  - archs:              [ armv7 ]\n"
             "    objc-classes:       [ _NSObject ]\n"
             "    objc-ivars:         [ _NSObject.isa ]\n")
    return source.replace(TOP_EXPORTS, "\n" + block, 1)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("sdk", type=Path, help="path to an iPhoneOS*.sdk directory")
    parser.add_argument("out_dir", type=Path, help="directory that is passed to the linker with both -L and -F")
    args = parser.parse_args()
    try:
        objc = strip_nsobject((args.sdk / LIBOBJC).read_text())
        cf = add_nsobject((args.sdk / COREFOUNDATION).read_text())
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    (args.out_dir / "CoreFoundation.framework").mkdir(parents=True, exist_ok=True)
    (args.out_dir / "libobjc.tbd").write_text(objc)
    (args.out_dir / "CoreFoundation.framework" / "CoreFoundation.tbd").write_text(cf)
    print(f"wrote libobjc.tbd and CoreFoundation.framework/CoreFoundation.tbd into {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
