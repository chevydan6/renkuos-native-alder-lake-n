# SPDX-License-Identifier: MIT
"""Offline L frame pass replay. Supply Q2-009-L engine.log as the only argument."""
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
owner = here.parents[5] / 'add-ons/kernel/bus_managers/intel_memory_owner'
log = Path(sys.argv[1]).read_bytes()
if not __debug__ or sys.byteorder != 'little':
    sys.exit('requires assertions and little endian')
assert hashlib.sha256(log).hexdigest() == '05645912b8c0b0585a9696a3fe45cfcc6a135ec538504a19f76ff05ed8e53500'
words = [int(x, 16) for row in log.splitlines() if row.startswith(b'RenkuOS ANV command dword=')
         for x in row.split(b':', 1)[1].split()]
payload = bytearray(struct.pack('<24046I', *words))
assert hashlib.sha256(payload).hexdigest() == '16f828bcddade7cc5639a7051b6ef9e6d00aad2962d6e0e943113547acbd5856'
pools = [b'dynamic pool', b'binding table pool', b'internal surface state pool',
         b'bindless surface state pool', b'user', b'indirect descriptors']
handles = {2, 3, 4, 5, 16, 22, 25, 27}
for name, handle, addr, size in re.findall(
        rb'ANV VM_BIND name=(.*?) handle=(\d+) address=(0x[\da-f]+) bytes=(\d+) ', log):
    if int(handle) in handles:
        payload += struct.pack('<QQII', int(addr, 16), int(size), int(handle), pools.index(name))
        handles.remove(int(handle))
assert not handles
count = 0
for dw, kind, handle, addr, size, data in re.findall(
        rb'ANV frame_state dword=(\d+) kind=([234]) handle=(\d+) addr=(0x[\da-f]+) bytes=(\d+) data=([\da-f]+)', log):
    if int(dw) >= 1361:
        continue
    raw = bytes.fromhex(data.decode())
    assert len(raw) == int(size) <= 64
    payload += struct.pack('<QIIII64s', int(addr, 16), int(handle), int(dw), int(kind), int(size), raw)
    count += 1
assert count == 13
with tempfile.TemporaryDirectory() as tmp:
    exe = tmp + '/pass-tables'
    for mode in ('normal', 'address', 'undefined'):
        print(mode, flush=True)
        flags = ['-O2'] if mode == 'normal' else ['-O1', '-fsanitize=' + mode, '-fno-sanitize-recover=all']
        subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', *flags, '-I', owner,
                        here / 'frame_pass_tables_test.cpp', '-o', exe], check=True)
        subprocess.run([exe], input=payload, check=True)
