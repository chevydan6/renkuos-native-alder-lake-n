#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pack one owner replay from a verified diagnostic log and optional outputs."""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("log", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--capture", type=Path)
parser.add_argument("--command-handle", required=True, type=lambda n: int(n, 0))
parser.add_argument("--command-offset", default=0, type=lambda n: int(n, 0))
parser.add_argument("--scratch-offset", default=0x100, type=lambda n: int(n, 0))
parser.add_argument("--expect", nargs=4, metavar=("STAGE", "RESULT", "KIND", "DETAIL"),
                    type=lambda n: int(n, 0), default=[0] * 4)
parser.add_argument("--modeled-word", nargs=2, metavar=("ADDRESS", "VALUE"), action="append",
                    type=lambda n: int(n, 0), default=[])
parser.add_argument("--model", choices=("transfer", "compute"))
parser.add_argument("--input-handle", type=int, default=0)
parser.add_argument("--output-handle", type=int, default=0)
args = parser.parse_args()
assert bool(args.model) == bool(args.capture)


log = args.log.read_text(errors="strict")
bind = re.compile(r"RenkuOS ANV VM_BIND name=(.*?) handle=(\d+) address=0x([0-9a-f]+)"
                  r" bytes=(\d+) flags=0x([0-9a-f]+)")
maps = {}
prefix, _, _ = log.partition("RenkuOS ANV command dword=0:")
for m in bind.finditer(prefix):
    name, handle, address, size, flags = m.groups()
    handle = int(handle)
    address, size, flags = int(address, 16), int(size), int(flags, 16)
    assert handle not in maps and flags in (0, 1)
    assert all(address >= base + length or base >= address + size
               for _, base, length, _, _ in maps.values())
    maps[handle] = name, address, size, flags, []
assert 0 < len(maps) <= 30 and sum(row[2] for row in maps.values()) <= 48 << 20
scratch, = [h for h, row in maps.items() if row[0] == "workaround"]
assert maps[args.command_handle][0] == "batch"

def place(address, data, expected_handle=None):
    handle, = [h for h, (_, base, size, _, _) in maps.items()
               if base <= address and address + len(data) <= base + size]
    assert expected_handle is None or handle == expected_handle
    _, base, _, _, chunks = maps[handle]
    chunks.append((address - base, data))

words = []
for index, row in re.findall(r"RenkuOS ANV command dword=(\d+):((?: [0-9a-f]{8})+)", log):
    assert int(index) == len(words)
    words.extend(int(word, 16) for word in row.split())
assert words and words[-1] == 0x05000000
command = struct.pack(f"<{len(words)}I", *words)
place(maps[args.command_handle][1] + args.command_offset, command, args.command_handle)
if args.capture:
    directory = args.capture
    manifest = json.loads((directory / "state.json").read_text())
    assert (directory / "command.bin").read_bytes() == command
    for pool in manifest["pools"]:
        data = (directory / pool["file"]).read_bytes()
        assert len(data) == pool["size"] and hashlib.sha256(data).hexdigest() == pool["sha256"]
        place(int(pool["base"], 16), data, pool["handle"])
    for upload in manifest["uploads"]:
        address = upload["shader_heap_gpu_va"]
        data = (directory / (address + "." + upload["stage"])).read_bytes()
        assert hashlib.sha256(data).hexdigest() == upload["sha256"]
        place(int(address, 16), data)
for address, value in args.modeled_word:
    assert args.capture and address % 4 == 0
    place(address, struct.pack("<I", value))
    print(f"modeled word at {address:#x} = {value:#x}")
if args.model:
    assert maps[args.output_handle][0:1] == ("user",)
    if args.model == "compute":
        assert maps[args.input_handle][0] == "user"
        assert args.input_handle != args.output_handle
with args.output.open("wb") as stream:
    expect = [args.expect[0], args.expect[1] & 0xffffffff, *args.expect[2:]]
    stream.write(struct.pack("<14Q", 2, len(maps), args.command_handle,
                             args.command_offset, len(command), scratch,
                             args.scratch_offset, {None: 0, "transfer": 1, "compute": 2}[args.model],
                             args.input_handle, args.output_handle, *expect))
    for handle, (_, base, size, flags, chunks) in maps.items():
        stream.write(struct.pack("<5Q", handle, base, size, flags, len(chunks)))
        end = 0
        for offset, data in sorted(chunks):
            assert offset >= end
            end = offset + len(data)
            stream.write(struct.pack("<2Q", offset, len(data)))
            stream.write(data)
print(f"packed {len(command)} command bytes, {len(maps)} logged bindings, "
      f"state={'captured pools and shaders' if args.capture else 'absent, other bytes zero'}")
