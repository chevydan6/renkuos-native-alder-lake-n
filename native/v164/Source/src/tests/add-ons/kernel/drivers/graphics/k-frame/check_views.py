# SPDX-License-Identifier: MIT
"""Host replay of the reviewed L log. Requires a little-endian build host."""
import hashlib
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

here = pathlib.Path(__file__).resolve().parent
owner = here.parents[5] / "add-ons/kernel/bus_managers/intel_memory_owner"
log = pathlib.Path(sys.argv[1]).read_bytes()
if not __debug__ or sys.byteorder != "little":
    sys.exit("requires assertions and little endian")
assert hashlib.sha256(log).hexdigest() == "05645912b8c0b0585a9696a3fe45cfcc6a135ec538504a19f76ff05ed8e53500"
binds = [(int(a, 16), int(n)) for a, n in re.findall(
    rb"ANV VM_BIND name=.*? handle=\d+ address=(0x[0-9a-f]+) bytes=(\d+) ", log)]
payload = bytearray()
roles = []
for dw, kind, data in re.findall(rb"ANV frame_state dword=(\d+) kind=(\d+) .*? data=([0-9a-f]+)", log):
    if kind == b"2":
        assert not roles
        # VS slots are descriptor data and RAW view. PS slots are the
        # attachment, optional descriptor data and optional sampled input.
        roles = {16: [1, 2], 24: [3, 1, 4], 8: [0 if int(dw) in (209, 899) else 3]}[len(data)]
    if kind != b"4":
        continue
    role = roles.pop(0)
    raw = bytes.fromhex(data.decode())
    addr = struct.unpack_from("<Q", raw, 32)[0] & ((1 << 48) - 1)
    matches = [(b, n) for b, n in binds if b <= addr < b + n]
    if role == 0:
        assert addr == 0
        matches = [(0, 0)]
    assert len(matches) == 1
    payload += struct.pack("<3Q", role, *matches[0]) + raw
assert not roles and len(payload) == 1205 * 88
with tempfile.TemporaryDirectory() as tmp:
    exe = tmp + "/views"
    for mode in ("normal", "address", "undefined"):
        print(mode, flush=True)
        flags = ["-O2"] if mode == "normal" else ["-O1", "-fsanitize=" + mode, "-fno-sanitize-recover=all"]
        subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags,
                        "-I", owner, here / "view_test.cpp", "-o", exe], check=True)
        subprocess.run([exe], input=payload, check=True)
