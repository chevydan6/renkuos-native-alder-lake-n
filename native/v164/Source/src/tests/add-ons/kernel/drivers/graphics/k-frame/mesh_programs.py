# SPDX-License-Identifier: MIT
"""Rebuild the low instruction heap from archived X shader uploads."""
import hashlib
import io
from pathlib import Path
import re
import sys
import tarfile


def mesh_programs(log):
    data = log.with_name("Q2009.anv-shaders.mda.tar").read_bytes()
    if hashlib.sha256(data).hexdigest() != "816aee61c41c6b893aa20256b1cb163caaba41296c91f67d84481e7599e30520":
        raise ValueError("unexpected X shader archive")
    heap = bytearray(65536)
    spans = []
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as archive:
        for member in archive:
            if not member.name.endswith(".bin"):
                continue
            match = re.search(r"-(?:VS|FS)-u([0-9a-f]{16})-n(\d+)\.bin$", member.name)
            if not match or not member.isfile() or member.size != int(match[2]):
                raise ValueError("unexpected X shader member")
            start = int(match[1], 16) - 0x300000000
            end = start + member.size
            if start < 0 or start % 64 or end > len(heap) or start == end:
                raise ValueError("invalid X shader extent")
            if any(start < b and a < end for a, b in spans):
                raise ValueError("overlapping X shader uploads")
            spans.append((start, end))
            heap[start:end] = archive.extractfile(member).read()
    if len(spans) != 39 or hashlib.sha256(heap).hexdigest() != "ed22b980585847217e0e1e8175a5fe07e77be6902b5e20ac69e0cc4417109c83":
        raise ValueError("incomplete X instruction heap")
    return heap


if __name__ == "__main__":
    Path(sys.argv[2]).write_bytes(mesh_programs(Path(sys.argv[1])))
