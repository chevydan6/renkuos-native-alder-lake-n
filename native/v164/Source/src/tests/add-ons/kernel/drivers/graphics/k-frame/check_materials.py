# SPDX-License-Identifier: MIT
"""Offline L frame pass replay. Supply Q2-009-L engine.log and optionally the compiler output directory."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
owner = here.parents[5] / 'add-ons/kernel/bus_managers/intel_memory_owner'
if len(sys.argv) not in (2, 3):
    sys.exit('usage: check_materials.py engine.log [compiler-directory]')
from frame_capture import frame_fixture
payload, association_payload = frame_fixture(Path(sys.argv[1]))
compiler_pair = bytearray()
if len(sys.argv) == 3:
    for name, length, expected in (
            ('original', 336, 'c0b7a0c6304763e36218673e632ff688519d00a2f8a367262ea11af9f43d39f6'),
            ('defined', 368, '5fc160c76b135262151135b968fecc575536e1b1743ad6a58182089d18f7c998')):
        binary = (Path(sys.argv[2]) / (name + '.bin')).read_bytes()
        assert len(binary) == length and hashlib.sha256(binary).hexdigest() == expected
        print(name, length, expected, flush=True)
        compiler_pair.extend(binary)
with tempfile.TemporaryDirectory() as tmp:
    exe = tmp + '/pass-tables'
    for mode in ('normal', 'address', 'undefined'):
        print(mode, flush=True)
        flags = ['-O2'] if mode == 'normal' else ['-O1', '-fsanitize=' + mode, '-fno-sanitize-recover=all']
        for suite, fixture in (('materials_test.cpp', payload),
                               ('association_test.cpp', association_payload)):
            subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            *flags, '-I', owner, here / suite, '-o', exe], check=True)
            subprocess.run([exe], input=fixture, check=True)
            if suite == 'materials_test.cpp':
                for scenario in ('bad-cookie', 'busy', 'tlb-fault', 'ambiguous', 'defined-vs',
                                 'retained-rollback', 'deferred-rollback'):
                    subprocess.run([exe, scenario], input=fixture, check=True)
                    if compiler_pair:
                        subprocess.run([exe, scenario, 'compiler-vs'], input=fixture + compiler_pair,
                                       check=True)
