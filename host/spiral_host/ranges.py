"""byte range bookkeeping used to record which parts of a layer a reader touched."""
from __future__ import annotations

from typing import Iterable


def merge(ranges: Iterable[tuple[int, int]]) -> list[tuple[int, int]]:
    """merges (offset, length) pairs into sorted, non overlapping, non adjacent ranges."""
    out: list[list[int]] = []
    for off, length in sorted((o, n) for o, n in ranges if n > 0):
        if out and off <= out[-1][0] + out[-1][1]:
            out[-1][1] = max(out[-1][1], off + length - out[-1][0])
        else:
            out.append([off, length])
    return [(o, n) for o, n in out]


class RangeRecorder:
    """collects ranges as they are read; merging is deferred so recording stays cheap."""

    def __init__(self) -> None:
        self._ranges: list[tuple[int, int]] = []

    def add(self, offset: int, length: int) -> None:
        if length > 0:
            self._ranges.append((offset, length))

    def merged(self) -> list[tuple[int, int]]:
        return merge(self._ranges)
