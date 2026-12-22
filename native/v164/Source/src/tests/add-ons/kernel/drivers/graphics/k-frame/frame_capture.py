# SPDX-License-Identifier: MIT
"""Shared frozen command and binding ranges for the L host tests."""
import hashlib
import re
import struct
import sys
import tarfile


def frame_prefix(log):
    if not __debug__:
        raise RuntimeError('requires assertions')
    assert hashlib.sha256(log).hexdigest() == '05645912b8c0b0585a9696a3fe45cfcc6a135ec538504a19f76ff05ed8e53500'
    words = [int(x, 16) for row in log.splitlines() if row.startswith(b'RenkuOS ANV command dword=')
             for x in row.split(b':', 1)[1].split()]
    payload = bytearray(struct.pack('<24046I', *words))
    assert hashlib.sha256(payload).hexdigest() == '16f828bcddade7cc5639a7051b6ef9e6d00aad2962d6e0e943113547acbd5856'
    pools = [b'dynamic pool', b'binding table pool', b'internal surface state pool',
             b'bindless surface state pool', b'user', b'indirect descriptors', b'workaround', b'shaders']
    handles = {2, 3, 4, 5, 7, 16, 18, 22, 25, 27, 29, 104, 108}
    for name, handle, addr, size in re.findall(
            rb'ANV VM_BIND name=(.*?) handle=(\d+) address=(0x[\da-f]+) bytes=(\d+) ', log):
        if int(handle) in handles:
            payload += struct.pack('<QQII', int(addr, 16), int(size), int(handle), pools.index(name))
            handles.remove(int(handle))
    assert not handles
    assert hashlib.sha256(payload).hexdigest() == 'b754d331ddb98eb0e1e276d1c80b6d2adeb192a2c18fbaba7cf477a9910d337d'
    return payload


def frame_fixture(path):
    if not __debug__ or sys.byteorder != 'little':
        raise RuntimeError('requires assertions and little endian')
    log = path.read_bytes()
    payload = frame_prefix(log)
    count = 0
    for dw, kind, handle, addr, size, data in re.findall(
            rb'ANV frame_state dword=(\d+) kind=([1234]) handle=(\d+) addr=(0x[\da-f]+) bytes=(\d+) data=([\da-f]+)', log):
        raw = bytes.fromhex(data.decode())
        assert len(raw) == int(size) <= 64
        payload += struct.pack('<QIIII64s', int(addr, 16), int(handle), int(dw), int(kind), int(size), raw)
        count += 1
    assert count == 1830
    association_payload = bytes(payload)
    archive = path.parent / 'shaders/Q2009.anv-shaders.mda.tar'
    assert hashlib.sha256(archive.read_bytes()).hexdigest() == 'ca7dde1bca055b99be4eb3cc82f542354bfcb8b8b9ca6c5083486f612f6fd675'
    with tarfile.open(archive) as f:
        for offset in (0x200, 0x380, 0x4e40, 0x5040, 0x5a80):
            token = f'-u{0x300000000 + offset:016x}-n'
            member, = [m for m in f.getmembers() if token in m.name and m.isfile()]
            data = f.extractfile(member).read()
            payload += struct.pack('<II32s', offset, len(data), hashlib.sha256(data).digest()) + data
    return payload, association_payload


def modeled_frame_constants(payload):
    """Synthetic host-only input after the pinned L fixture, never capture data."""
    words = struct.unpack_from('<24046I', payload)
    # Conditional Q2-050 console at 256 square and scale one. Draw 6 is
    # the background. Spaces take width but emit no title glyph.
    title = 'Yamagi Quake II v8.71pre'
    prefix = [struct.pack('<8f', 0, 0, 1, 1, 0, 0, 1, 1)]
    for j, char in enumerate(title):
        if char == ' ':
            continue
        glyph = 128 + ord(char)
        x = 256 - 8 * len(title) - 5 + 8 * j
        prefix.append(struct.pack('<8f', x / 256, 221 / 256, 8 / 256, 8 / 256,
                                  glyph % 16 / 16, glyph // 16 / 16, 1 / 16, 1 / 16))
    assert len(prefix) == 22
    vs = [i for i, w in enumerate(words) if w == 0x78150409]
    ps = [i for i, w in enumerate(words) if w == 0x78170409]
    assert len(vs) == 596 and len(ps) == 597 and ps[0] == 694
    # The frozen packet listing includes two intervening MI_NOOPs.
    assert [(a + 11, b) for a, b in zip(vs, ps[1:]) if a + 11 != b] == [
        (4079, 4080), (16355, 16356)]
    assert words[4079] == words[16355] == 0
    result = bytearray()

    def record(dw, data):
        assert words[dw + 2] == (len(data) // 32) << 16
        result.extend(struct.pack('<I64s', dw, data))

    # Synthetic non-underwater startup. The 64-byte range begins at byte 64.
    record(ps[0], struct.pack('<16f', 0, 0, 1, 256, 256, 0, 0, 1, 0, 0, 256, 256, 0, 0, 0, 0))
    for i, (v, p) in enumerate(zip(vs, ps[1:])):
        # Distinct later transforms test draw order, not gameplay predictions.
        transform = prefix[i] if i < len(prefix) else struct.pack(
            '<8f', (i % 32) / 32, (i // 32) / 32, 1/32, 1/32, 0, 0, 1, 1)
        record(v, transform)
        # Gamma is one. Unused padding marks each record independently.
        record(p, struct.pack('<8f', 0, 1, 0, 0, 0, 0, 0, i + 1))
    return result
