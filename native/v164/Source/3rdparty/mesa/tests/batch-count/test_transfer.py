#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the patched ANV submit function with a modeled private transport."""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def test(build, capture, out):
    here = Path(__file__).resolve().parent
    data = capture.read_bytes()
    assert hashlib.sha256(data).hexdigest() == (
        '6667357414bfe1c3afed9a8005d9afd05272360b9eb2a58660df3511a640db39')
    entry, = [e for e in json.loads((build / 'compile_commands.json').read_text())
              if e['file'].endswith('/renkuos/anv_kmd_backend.c')]
    source = (build / entry['file']).resolve().parent
    assert (source / 'renkuos_transfer_capture.h').read_bytes() == (
        here.parent / 'renkuos_transfer_capture.h').read_bytes()
    args = shlex.split(entry['command'])
    args = args[:args.index('-MD')]
    out.mkdir(parents=True, exist_ok=True)
    for mode in ('normal', 'address', 'undefined'):
        flags = [] if mode == 'normal' else ['-fsanitize=' + mode, '-fno-sanitize-recover=all']
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp) / 'transfer.o'
            subprocess.run([*args, *flags, '-I' + str(source.parent), '-o', obj,
                            '-c', here / 'transfer.c'], cwd=build, check=True)
            exe = Path(tmp) / 'probe'
            subprocess.run(['gcc', '-no-pie', '-Wl,--gc-sections,-z,noexecstack', *flags,
                            '-DTRANSFER_TEST', '-o', exe, obj, here / 'stubs.c', '-lm'],
                           check=True)
            # First rectangle of J with a synthetic MI_BATCH_BUFFER_END.
            assert data[262*4:263*4] == bytes.fromhex('0500007b')
            single = data[:269*4] + bytes.fromhex('00000005')
            for case in ('single-ok', 'single-off', 'single-trace', 'single-opt',
                         'single-stage', 'single-accepted', 'single-cleanup', 'off', 'trace', 'opt', 'ok', 'second', 'stage', 'accepted', 'wrongqueue',
                         'cleanup', 'cleanupstage', 'badinfo', 'stale', 'short', 'cross', 'missing', 'foreign',
                         'ambiguous', 'handle', 'outside'):
                payload = single if case.startswith('single-') else data
                mode_case = case.removeprefix('single-')
                env = {}
                if mode_case not in ('off', 'opt'):
                    env['RENKUOS_ANV_TRACE'] = '1'
                if mode_case not in ('off', 'trace'):
                    env['RENKUOS_ANV_TRANSFER_TRACE'] = '1'
                p = subprocess.run([exe, case], env=env, input=payload, capture_output=True)
                if p.returncode:
                    raise RuntimeError((mode, case, p.returncode, p.stderr[-2000:]))
                lines = p.stderr.decode().splitlines()
                records = [s for s in lines if s.startswith('RenkuOS ANV transfer ')]
                if mode_case in ('off', 'trace', 'opt', 'stage', 'accepted', 'wrongqueue',
                            'cleanup', 'cleanupstage', 'badinfo', 'stale'):
                    assert not records and b'0075_TRANSFER_TRACE' not in p.stderr
                else:
                    assert records[0] == f'RenkuOS ANV transfer begin bytes={len(payload)}'
                    complete = mode_case in ('ok', 'second')
                    assert records[-1] == ('RenkuOS ANV transfer end records='
                                           f'{len(records)-2} complete={int(complete)}')
                    if case == 'single-ok':
                        assert len(records) == 8
                        assert all('draw=1 kind=' + str(k) + ' ' in records[k+1]
                                   for k in range(6))
                    elif complete:
                        assert len(records) == 626
                        if case == 'ok':
                            (out / f'modeled-{mode}.log').write_bytes(p.stderr)
                        assert (out / 'modeled-normal.log').read_bytes() == p.stderr
                print('PASS', mode, case)


if __name__ == '__main__':
    test(*(Path(s).resolve() for s in sys.argv[1:]))
