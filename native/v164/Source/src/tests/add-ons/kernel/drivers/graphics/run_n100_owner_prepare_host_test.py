#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the Haiku x86_64 production preflight TU on an x86_64 Linux host.

Generate compile_commands.json with 'jam -n -a -c intel_memory_owner' in
the configured Haiku build directory. Its generated kernel headers and
build packages must already be available.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import struct
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from validate_n100_lifecycle_receipt import parse_kernel_reclaim_line


def mesh_pools(path):
    """Rehydrate the captured state records. All other pool bytes stay modeled."""
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != "cf14196a5e3775e5436ceda41f920d3ee2aefc0c446f7315b2502874130a09a0":
        raise ValueError("unexpected X engine log")
    bases = {2: 0x3c0000000, 3: 0x100000000, 4: 0x140000000, 5: 0xc0000000}
    pools = {h: bytearray(2097152) for h in bases}
    bindings = [(int(h), int(a, 16), int(n)) for h, a, n in re.findall(
        rb"RenkuOS ANV VM_BIND name=[^\n]+ handle=(\d+) address=0x([0-9a-f]+) bytes=(\d+)",
        raw.split(b"RenkuOS ANV mesh_state begin")[0])]
    views = set()
    seen = {}
    records = 0
    for line in raw.splitlines():
        if not line.startswith(b"RenkuOS ANV frame_state "):
            continue
        match = re.fullmatch(rb"RenkuOS ANV frame_state dword=\d+ kind=[1-4] handle=(\d+) "
                             rb"addr=0x([0-9a-f]+) bytes=(\d+) data=([0-9a-f]+)", line)
        if not match:
            raise ValueError("malformed X state")
        handle = int(match[1])
        offset = int(match[2], 16) - bases[handle]
        data = bytes.fromhex(match[4].decode())
        if offset < 0 or len(data) != int(match[3]) or offset + len(data) > len(pools[handle]):
            raise ValueError("invalid X pool range")
        for i, b in enumerate(data):
            if seen.setdefault((handle, offset + i), b) != b:
                raise ValueError("inconsistent X state")
        pools[handle][offset:offset + len(data)] = data
        if b" kind=4 " in line:
            d = struct.unpack("<16I", data)
            if d[0] == 0x87fd4000:
                length = d[11]  # RAW view size in the X descriptors
            elif d[0] in (0x231d7000, 0x231db000):
                # X uses a single tiled slice. Cover the full QPitch in
                # four-row units, including mip storage and page padding.
                length = ((d[3] + 1) * (d[1] & 0xffff) * 4 + 4095) & ~4095
            elif d[0] == 0xf31c3000 and not (d[8] or d[9]):
                length = 0  # null target
            else:
                raise ValueError("unexpected X surface")
            if length:
                address = ((d[9] << 32) | d[8]) & ((1 << 48) - 1)
                matches = [m for m in bindings if m[1] <= address
                           and address + length <= m[1] + m[2]]
                if len(matches) != 1:
                    raise ValueError("unmapped or ambiguous X surface")
                views.add((matches[0], address, length))
        records += 1
    if records != 2834 or len(seen) != 48564:
        raise ValueError("incomplete X state")
    # Existing depth/color, indirect descriptor and VS uniform allocations.
    extra = sorted({m for m, _, _ in views if m[0] not in (22, 27, 81)})
    if len(extra) != 16 or sum(m[2] for m in extra) != 15990784 or len(views) != 517:
        raise ValueError("unexpected X view coverage")
    maps = b"".join(struct.pack("<QQQ", *m) for m in extra)
    checks = b"".join(struct.pack("<QQQ", m[0], a, n) for m, a, n in sorted(views))
    sys.path.insert(0, str(Path(__file__).resolve().parent / "k-frame"))
    from mesh_programs import mesh_programs
    return b"".join(pools.values()) + maps + checks + mesh_programs(path)


def warped_transitions(mesh, primary):
    """Exercise AE shader packets on ten X draws with captured X state pools."""
    if hashlib.sha256(primary).hexdigest() != "956c06405c6a99ddd666f8afd5d387f064e1437ca98f802f1cbba94038852f62":
        raise ValueError("unexpected AE primary")
    ae = struct.unpack("<26662I", primary)
    data = bytearray(mesh)
    # X and AE have compatible colored vertex layouts. Preserve X addresses,
    # including each 1024-byte RAW view, and use AE's wider slot 3 prefix.
    for dst, src, count in ((21934, 24926, 9), (21949, 24946, 12)):
        struct.pack_into(f"<{count}I", data, 4 * dst, *ae[src:src + count])
    for word in [21978, *range(22025, 22370, 43)]:
        if struct.unpack_from("<3I", data, word * 4) != (0x78150409, 0, 0x10002):
            raise ValueError("unexpected X vertex constants")
        struct.pack_into("<I", data, 4 * (word + 2), ae[24981])
    yield "ten indexed draws", data + bytes(1)
    # Vary primitive count without changing the validated index allocation.
    struct.pack_into("<I", data, 4 * 22012, 3)
    yield "short first draw", data + bytes(1)
    struct.pack_into("<I", data, 4 * 21980, 0x10002)
    yield "reject short prefix", data + bytes([2])


def point_transition(mesh, primary):
    """Model a direct sprite draw and triangle restore using X pools and AB packets."""
    if hashlib.sha256(primary).hexdigest() != "385666f0352af3c4a6c153a90fdb8b2b351ed568b4ac7d268dcffc404ebdbd25":
        raise ValueError("unexpected AB primary")
    ab = struct.unpack("<23522I", primary)
    x = struct.unpack_from("<23868I", mesh)
    # Use X vertex storage, shared blend, VS pushes and the matching RAW view.
    p = list(ab[21446:21569])
    p[:5] = x[21869:21874]
    p[90:103] = x[21976:21989]
    p[105:107] = x[22000:22002]
    # A one-entry PS table refers to the existing world color surface.
    data = bytearray(mesh)
    base = 95472 + 3 * 2097152 + 0x50000
    if any(data[base + 0xffe0:base + 0x10000]):
        raise ValueError("occupied point table slot")
    data[base + 0xffe0:base + 0xffe4] = data[base + 0x4cc0:base + 0x4cc4]
    p[108] = 0xffe0
    # Restore SWIZ, CLIP, topology and SF before X rebinds the triangle pipeline.
    p.extend(ab[21588:21599] + ab[21611:21617] + ab[21628:21632])
    return data + bytes([8]) + struct.pack("<144I", *p)


def point_controls(transition):
    start = len(transition) - 144 * 4
    for name, index, value in (
            ("unrestored clip", 136, 0xc4000001),
            ("triangle setup", 87, 0x02004808),
            ("missing sprite coordinates", 38, 0),
            ("extra sprite attribute", 38, 3),
            ("indexed point list", 114, 256),
            ("empty point list", 115, 0),
            ("short vertex buffer", 4, 28 * 256 - 1),
            ("bad color stride", 1, 0x02044014),
            ("triangle topology", 72, 4),
            ("missing point color", 76, 0x0285000c),
            ("disabled blending", 89, 0x4398e600)):
        data = bytearray(transition)
        data[start - 1] = 9
        struct.pack_into("<I", data, start + 4 * index, value)
        yield name, data
    for name, pos in (("VS size clamp", 0xcc0 + 29 * 16),
                      ("VS URB send", 0xcc0 + 30 * 16 + 12),
                      ("FS halt target", 0xf00 + 13 * 16 + 8),
                      ("FS RT write", 0xf00 + 25 * 16 + 12)):
        data = bytearray(transition)
        data[start - 1] = 10
        data[start - 1 - 65536 + pos] ^= 1
        yield name, data
    data = bytearray(transition)
    data[start - 1] = 11
    struct.pack_into("<I", data, 95472 + 3 * 2097152 + 0x5ffe0, 0)
    yield "missing point color target", data


def mesh_material_controls(mesh):
    # Modify one field in an otherwise intact X replay. The original
    # allocation inventory is kept unchanged for every negative control.
    def pool(handle, offset):
        return 95472 + (handle - 2) * 2097152 + offset

    for name, pos, old, new in (
            ("warp reads its output", pool(4, 0x40 + 32), 0xffca0000, 0xffa00000),
            ("post skips warp", pool(4, 0xc0 + 32), 0xffa00000, 0xffca0000),
            ("world aliases UI", pool(3, 0x13040 + 32), 0xffca0000, 0xffef0000),
            ("warp sampler normalized", pool(2, 0x89ce0 + 12), 0x492, 0x92),
            ("border overlaps sampler", pool(2, 0x89ce0 + 8), 0x482c0, 0xd0480),
            ("unmapped second texture", pool(4, 0xce40 + 32), 0xfa0a0000, 0),
            ("second sampler disabled", pool(2, 0xd01e0 + 16), 0x50324000, 0xd0324000)):
        data = bytearray(mesh)
        if struct.unpack_from("<I", data, pos)[0] != old:
            raise ValueError(f"unexpected input for {name}")
        struct.pack_into("<I", data, pos, new)
        yield name, data

    data = bytearray(mesh)
    for pos in (pool(3, 0x13040 + 32), pool(4, 0x40 + 32)):
        if struct.unpack_from("<I", data, pos)[0] != 0xffca0000:
            raise ValueError("unexpected world color target")
        struct.pack_into("<I", data, pos, 0xffca1000)
    yield "matching but misaligned Ys target and view", data
    for name, address in (("indirect aliases vertex", 0xffffeffefee00000),
                          ("indirect aliases sampled image", 0xffffeffefcaa7000)):
        data = bytearray(mesh)
        struct.pack_into("<Q", data, pool(3, 0x2b00 + 32), address)
        yield name, data


def check_reclamation(scenario, output):
    reclaim_lines = [line for line in output.splitlines()
        if "intel_memory_owner: buffer session reclaimed " in line]
    if len(reclaim_lines) != 1:
        raise RuntimeError(
            f"scenario {scenario}: expected exactly one owner reclaim line, "
            f"found {len(reclaim_lines)}")
    reclaim = parse_kernel_reclaim_line(reclaim_lines[0])
    if any(reclaim[key] != 0 for key in (
            "queue_handles", "queue_instances", "tickets", "roots",
            "bindings", "pins", "pages", "objects")):
        raise RuntimeError(
            f"scenario {scenario}: reclaim retains resources: {reclaim}")
    close_marker = ("intel_memory_owner: device-used buffer session close "
                    "requested id=92 team=32")
    reset_marker = ("intel_memory_owner: private RCS reset and TLB "
                    "invalidation confirmed")
    pending = [row for row in output.splitlines() if row.startswith("HOST pending ")]
    if scenario == 95 and pending:
        raise RuntimeError("unexpected deferred close on unused queue")
    if scenario == 95:
        if (reclaim["session"] != 92 or reclaim["team"] != 32 or reclaim["device_used"]
                or reclaim["queue"] or reclaim["sequence"] or close_marker in output
                or reset_marker in output or "PASS modeled successor" in output):
            raise RuntimeError(f"unexpected unused session lifecycle: {reclaim}")
        return
    if (reclaim["session"] != 92 or reclaim["team"] != 32
            or reclaim["device_used"] != 1 or reclaim["queue"] != 1
            or reclaim["sequence"] != {96: 4, 97: 2}.get(scenario, 1)):
        raise RuntimeError(
            f"scenario {scenario}: reclaim identity does not match the "
            f"submitted transaction: {reclaim}")
    if scenario in (96, 97):
        marker = "PASS modeled final session reclaimed at close, retire bank remains owned"
        if (pending or reset_marker in output or "PASS modeled successor" in output
                or output.count(close_marker) != 1 or output.count(marker) != 1
                or not output.index(close_marker) < output.index(reclaim_lines[0]) < output.index(marker)):
            raise RuntimeError("expected unassisted modeled game close")
        return
    normal = scenario == 93
    handoff = "PASS modeled successor retirement released prior arena"
    if normal and not any(line in (handoff + " only", handoff + " and auxiliary storage")
                          for line in output.splitlines()):
        raise RuntimeError(f"scenario {scenario}: missing successor retirement record")
    event = handoff if normal else reset_marker
    if (output.count(close_marker) != 1 or output.count(reset_marker) != int(not normal)
            or output.count(handoff) != int(normal)):
        raise RuntimeError(f"scenario {scenario}: unexpected close, reset or handoff count")
    close_index = output.index(close_marker)
    event_index = output.index(event)
    reclaim_index = output.index(reclaim_lines[0])
    # Scenario 60 injects an owner teardown refusal after reset.
    # Others retain the active context until reset or successor retirement.
    bindings = 2 if scenario < 91 else (3 if scenario == 94 else 17)
    expected = (f"HOST pending id=92 team=32 retire_active={int(scenario != 60)} "
                f"owner_faulted={int(scenario == 60)} outstanding_tickets=0 root_leases=0 "
                f"bindings={bindings} client_objects_present={int(scenario != 94)}")
    attempts = 1 if scenario in (59, 60) else 2
    end = reclaim_index if scenario == 60 else event_index
    if (pending != [expected] * attempts
            or not close_index < output.index(expected) <= output.rindex(expected) < end):
        raise RuntimeError(f"scenario {scenario}: unexpected pending state: {pending}")
    order = (close_index < event_index < reclaim_index if scenario in (59, 68, 91, 92, 93, 94, 96, 97)
             else event_index < close_index < reclaim_index)
    if not order:
        raise RuntimeError(f"scenario {scenario}: invalid close, retirement or reclaim order")



def check_frame_outcome(output, stream, scenario):
    """Verify classification and cancellation precede the outer submit controls."""
    steps = [
        stream,
        'PASS original client shader validator matches all five relocated span results',
        'PASS both contexts reference the leased root, three stores target the bound cookie page',
        'PASS host prepared frame queue image, depth and push, client=176 retire=24',
        'PASS production classifier prepared frame, 16 segments, four outputs, cancelled',
    ]
    if scenario != 95:
        steps.append('BEGIN outer submit replay')
    rows = output.splitlines()
    if [row for row in rows if row in steps] != steps:
        raise RuntimeError('missing, repeated or out-of-order host frame evidence')
    failures = [i for i, row in enumerate(rows)
                if row.startswith('intel_memory_owner: private RCS submit failed ')]
    if len(failures) != (1 if scenario == 95 else 4 if scenario in (96, 97) else 3) or failures[0] <= rows.index(steps[-1]):
        raise RuntimeError('unexpected frame submission failure count or order')
    if scenario == 96:
        preserved = 'PASS later rejection preserved last completed receipt before final close'
        if (not rows[failures[-1]].endswith('retire_active=0')
                or not rows.index('PASS production entry, modeled completion, four client planes and guards verified')
                < failures[-1] < rows.index(preserved)):
            raise RuntimeError('missing rejection after final completed submission')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compile_commands", type=Path)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("--sanitize", choices=("address", "undefined"))
    parser.add_argument("--scenario", type=int, help="run one owner-preflight scenario")
    parser.add_argument("--frame-log", type=Path,
                        help="also exercise L classification (91), constants (92), "
                             "successor handoff (93), client destruction (94) unused queue (95), "
                             "modeled submission (96) and late wrapper failure (97)")
    parser.add_argument("--ba-primary", type=Path, help="BA primary for private submission replay")
    parser.add_argument("--az-primary", type=Path, help="AZ primary for private submission replay")
    parser.add_argument("--mesh-primary", type=Path, help="trial V primary for scenarios 98 and 99")
    parser.add_argument("--mesh-log", type=Path, help="trial X engine log for measured mesh state")
    parser.add_argument("--warp-primary", type=Path, help="AE primary for modeled X warped draws")
    parser.add_argument("--point-primary", type=Path, help="AB primary for the modeled X point transition")
    args = parser.parse_args()
    if args.ba_primary:
        if not args.mesh_log or args.scenario not in (None, 98):
            parser.error("--ba-primary requires --mesh-log and scenario 98 or a complete run")
        ba = args.ba_primary.read_bytes()
        if hashlib.sha256(ba).hexdigest() != "15d5d2eeec8ce4104f70ce4e87f04170778b99ace275401d3374643a8d084722":
            parser.error("unexpected AZ primary")
    if args.az_primary:
        if not args.mesh_log or args.scenario not in (None, 98):
            parser.error("--az-primary requires --mesh-log and scenario 98 or a complete run")
        az = args.az_primary.read_bytes()
        if hashlib.sha256(az).hexdigest() != "4c991e3d813239f95f8db326a12f390ec6640b62c098d6897079bc7bb64d45ee":
            parser.error("unexpected AZ primary")
    if args.warp_primary and (not args.mesh_log or args.scenario not in (None, 98)):
        parser.error("--warp-primary requires --mesh-log and scenario 98 or a complete run")
    if args.point_primary and (not args.mesh_log or args.scenario not in (None, 98)):
        parser.error("--point-primary requires --mesh-log and scenario 98 or a complete run")
    if args.mesh_log and not args.mesh_primary:
        parser.error("--mesh-log requires --mesh-primary")
    if args.scenario in (98, 99) and not args.mesh_primary:
        parser.error("scenarios 98 and 99 require --mesh-primary")
    if args.mesh_primary:
        if args.scenario not in (None, 98, 99):
            parser.error("--mesh-primary requires scenario 98, 99 or a complete run")
        mesh = args.mesh_primary.read_bytes()
        if hashlib.sha256(mesh).hexdigest() != "fbd1c6998155887fc1c5b33ea32dc67b5e105e62f872a2773ce3920cae87854e":
            parser.error("unexpected mesh primary")
    if args.scenario in (91, 92, 93, 94, 95, 96, 97) and args.frame_log is None:
        parser.error("scenarios 91 through 97 require --frame-log")
    if args.frame_log is not None and args.scenario not in (None, 91, 92, 93, 94, 95, 96, 97):
        parser.error("--frame-log is for scenarios 91 through 97 or a complete run")
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        parser.error("requires x86_64 Linux and the Haiku x86_64 kernel toolchain")
    tests = Path(__file__).resolve().parent
    output = args.build_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    commands = json.loads(args.compile_commands.read_text())
    owner = next(row for row in commands if Path(row["file"]).name == "IntelMemoryOwner.cpp")
    flags = owner.get("arguments") or shlex.split(owner["command"])
    source = (Path(owner["directory"]) / owner["file"]).resolve()
    if source != tests.parents[5] / "src/add-ons/kernel/bus_managers/intel_memory_owner/IntelMemoryOwner.cpp":
        parser.error("compilation database must use the same source tree as this test")
    if args.mesh_log:
        mesh += mesh_pools(args.mesh_log)
        flags.append("-DHOST_MESH_POOLS")
    mode = args.sanitize or "normal"
    obj = output / f"owner-prepare-{mode}.o"
    binary = output / f"owner-prepare-{mode}"
    flags[flags.index("-c") + 1] = str(tests / "intel_n100_owner_prepare_host_test.cpp")
    flags[flags.index("-o") + 1] = str(obj)
    # Compile the exact submit and close functions in a host-only namespace
    # so hardware readiness can be modeled without driver test hooks.
    owner_text = source.with_name("NativeBufferObjects.inc").read_text()
    start = owner_text.index("static status_t\nRenderPrivateQueueSubmit(")
    end = owner_text.index("static status_t\nRenderBufferCreate(", start)
    include = output / f"submit-{mode}.inc"
    parts = []
    for name in ("RenderQueueRunClientTransaction", "RenderQueuePrepareClient",
                 "RenderQueueSubmitClient", "RenderQueueRunTransaction"):
        first = owner_text.index("static bool\n" + name + "(")
        last = owner_text.index("\n}", first) + 2
        parts.append(owner_text[first:last])
    parts.append(owner_text[start:end])
    for name in ("RenderBufferVmUnbind", "RenderBufferDestroy"):
        start = owner_text.index("static status_t\n" + name + "(")
        end = owner_text.index("\n}", start) + 2
        parts.append(owner_text[start:end])
    include.write_text("\n".join(parts) + "\n")
    flags.append(f'-DHOST_OWNER_SUBMIT="{include}"')
    # Only the ownership handoff after successful transaction retirement.
    # Preserve the production block verbatim. No device transaction runs here.
    start = owner_text.index("\tauto* priorStorage = sRenderQueuePriorStorage;",
                             owner_text.index("\nRenderQueueRunClientTransaction("))
    end = owner_text.index("\n}", start)
    handoff = output / f"handoff-{mode}.inc"
    handoff.write_text(owner_text[start:end] + "\n")
    flags.append(f'-DHOST_OWNER_HANDOFF="{handoff}"')
    # Replay the real post-execution cleanup before any validating lookup.
    start = owner_text.index("const status_t executed = NativeRenderExecutePrivateQueue(work,")
    start = owner_text.index("// A successful context change", start)
    end = owner_text.index("if (transaction.clientPreparationOperation", start)
    cleanup = output / f"post-execute-{mode}.inc"
    cleanup.write_text(owner_text[start:end].rstrip() + "\n")
    flags.append(f'-DHOST_OWNER_POST_EXECUTE="{cleanup}"')
    sanitizer = [f"-fsanitize={args.sanitize}", "-fno-sanitize-recover=all"] if args.sanitize else []
    # ASan's registration of the complete kernel module table would retain
    # the hardware-only entrypoints, which have no Linux implementations.
    # Instrument stack/heap accesses in every reachable driver function.
    kernel_asan = ["--param=asan-globals=0"] if args.sanitize == "address" else []
    subprocess.run([*flags, *kernel_asan, "-ffunction-sections", "-fdata-sections",
                    "-Wno-unused-function", *sanitizer], cwd=owner["directory"], check=True)
    host_flags = []
    if args.sanitize:
        host_flags.append("-DHOST_SANITIZED")
    # GNU ld.bfd 2.42 can relax the target object's GOTPCRELX push of
    # an index callback into a call. Preserve the compiler's argument
    # passing in this Linux-only host link.
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-no-pie",
                    "-Wl,--no-relax,--gc-sections,--wrap=dprintf,-z,noexecstack", *sanitizer,
                    *host_flags,
                    str(tests / "intel_n100_owner_prepare_host_shims.cpp"),
                    str(obj), "-o", str(binary)], check=True)
    scenarios = [args.scenario] if args.scenario is not None else range(98 if args.frame_log else 91)
    if args.mesh_primary and args.scenario is None:
        scenarios = [*scenarios, 98, 99]
    if args.scenario is None:
        scenarios = [*scenarios, *range(100, 117)]
    original_shader_rows = None
    for scenario in scenarios:
        if scenario in (98, 99):
            command = [str(binary), str(scenario)]
            subprocess.run(command, input=mesh + (bytes(1) if args.mesh_log else b""), check=True)
            if args.mesh_log and scenario == 98:
                if args.ba_primary:
                    replay = subprocess.run(command, input=mesh + bytes([29]) + ba,
                                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
                    print(replay.stdout.decode(), flush=True)
                    # X lacks the BA vertex mappings. Require the production
                    # analyzer to reach vertex checks after the full composite.
                    if (b"phase=17 location=mesh-boundary dword=7273 packet=7a000204 subcheck=vertex-views"
                            not in replay.stdout or b"subcheck=composite-structure" in replay.stdout):
                        raise RuntimeError("BA did not reach the modeled vertex boundary")
                for control in range(30, 36):
                    print(f"production rebind control {control}", flush=True)
                    subprocess.run(command, input=mesh + bytes([control]), check=True)
                if args.az_primary:
                    replay = subprocess.run(command, input=mesh + bytes([22]) + az,
                                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
                    print(replay.stdout.decode(), flush=True)
                    # X lacks the AZ vertex mappings. Require the production
                    # analyzer to reach vertex checks after the full composite.
                    if (b"phase=17 location=mesh-boundary dword=16150 packet=7a000204 subcheck=vertex-views"
                            not in replay.stdout or b"subcheck=composite-structure" in replay.stdout):
                        raise RuntimeError("AZ did not reach the modeled vertex boundary")
                for control in range(23, 29):
                    print(f"production clear control {control}", flush=True)
                    subprocess.run(command, input=mesh + bytes([control]), check=True)
                subprocess.run(command, input=mesh + bytes([7]), check=True)
                for control, label in enumerate(("scratch barrier", "clear elements",
                                                 "overlay rebind", "invalid join",
                                                 "blend pointer then control", "blend control then pointer",
                                                 "invalid blend join"), 15):
                    subprocess.run(command, input=mesh + bytes([control]), check=True)
                    print(f"PASS production mesh layout {label}", flush=True)
                # Select the already captured shared-alpha record from X.
                # Test depth-write enable independently from color blending.
                for depth, pointer, control in ((0x52, 0x88281, 12), (0x53, 0x88281, 12),
                                                (0x56, 0x88281, 13), (0x52, 0xd0181, 14)):
                    interval = struct.pack("<8I", 0x784e0002, depth, 0, 0,
                                           0x784d0000, 0x6398e600, 0x78240000, pointer)
                    subprocess.run(command, input=mesh + bytes([control]) + interval, check=True)
                    print(f"PASS translucent depth={depth:#x} blend={pointer:#x} control={control}", flush=True)
                if args.warp_primary:
                    for name, data in warped_transitions(mesh, args.warp_primary.read_bytes()):
                        subprocess.run(command, input=data, check=True)
                        print(f"PASS warped UV {name}", flush=True)
                if args.point_primary:
                    transition = point_transition(mesh, args.point_primary.read_bytes())
                    subprocess.run(command, input=transition, check=True)
                    for count in (1, 3, 257):
                        data = bytearray(transition)
                        struct.pack_into("<I", data, -4 * (144 - 115), count)
                        subprocess.run(command, input=data, check=True)
                    for name, data in point_controls(transition):
                        subprocess.run(command, input=data, check=True)
                        print(f"PASS point control {name}", flush=True)
                subprocess.run(command, input=mesh + bytes([6]), check=True)
                print("PASS mesh wrapper failure control after modeled completion", flush=True)
                for name, control in mesh_material_controls(mesh):
                    subprocess.run(command, input=control + bytes([1]), check=True)
                    print(f"PASS mesh material control {name}", flush=True)
                for pos in (0x2110, 0x4e40 + 432, 0x5040 + 400, 0x3040 + 352):
                    control = bytearray(mesh)
                    control[pos - 65536] ^= 1
                    subprocess.run(command, input=control + bytes([2]), check=True)
                    print(f"PASS mesh program control {pos:#x}", flush=True)
                for word, value in ((28, 0x1001), (24, 6)):
                    control = bytearray(mesh)
                    struct.pack_into("<I", control, 4 * word, value)
                    subprocess.run(command, input=control + bytes([2]), check=True)
                    print(f"PASS mesh instruction window control DW{word}", flush=True)
                for word, mask, expected in ((61, 16, 5), (72, 1, 5), (22441, 1, 4),
                                             (317, 0x100000, 2), (14046, 0x1800, 2), (434, 1, 4)):
                    control = bytearray(mesh)
                    original = struct.unpack_from("<I", control, 4 * word)[0]
                    struct.pack_into("<I", control, 4 * word, original ^ mask)
                    subprocess.run(command, input=control + bytes([expected]), check=True)
                    print(f"PASS mesh vertex control DW{word}", flush=True)
                # X logged only the first 12 bytes of each blend record.
                # The modeled zero tail must still be validated in full.
                control = bytearray(mesh)
                control[95472 + 0x88280 + 67] = 1
                subprocess.run(command, input=control + bytes([3]), check=True)
                print("PASS mesh assembly control nonzero blend tail", flush=True)
        elif scenario in (91, 92, 93, 94, 95, 96, 97):
            sys.path.insert(0, str(tests / 'k-frame'))
            from frame_capture import frame_fixture, modeled_frame_constants
            fixture = frame_fixture(args.frame_log)[0]
            if scenario == 92:
                fixture.extend(modeled_frame_constants(fixture))
            result = subprocess.run([str(binary), str(scenario)], input=fixture,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if result.returncode:
                sys.stderr.buffer.write(result.stdout)
                result.check_returncode()
            output = result.stdout.decode()
            check_reclamation(scenario, output)
            success = 'PASS production entry, modeled completion, four client planes and guards verified'
            if output.count(success) != int(scenario in (96, 97)):
                raise RuntimeError("unexpected modeled completion count")
            if output.count('PASS both contexts reference the leased root') != 1:
                raise RuntimeError('missing auxiliary mapping evidence')
            if output.count('PASS released 14 client stores before close') != int(scenario == 94):
                raise RuntimeError('unexpected client release count')
            if output.count('PASS 1193 modeled constant records') != int(scenario == 92):
                raise RuntimeError('unexpected modeled constant verification count')
            shader_rows = [line for line in output.splitlines()
                           if 'private RCS shader preflight failure' in line]
            if len(shader_rows) != 4 or (original_shader_rows is not None
                                         and shader_rows != original_shader_rows):
                raise RuntimeError('unexpected client shader results with modeled inputs')
            original_shader_rows = shader_rows
            print(output, end='')
            expected_end = ('PASS unused queue reclaimed without reset or successor' if scenario == 95
                            else 'PASS outer submit rejected invalid index')
            if output.count(expected_end) != 1:
                raise RuntimeError('outer submit replay did not complete')
            cpu = ('intel_memory_owner: CPU frame inspection queue=1 depth_clear=241 '
                   'flush=278 next=290 indexed=596 writes=12')
            before, marker, after = output.partition('BEGIN outer submit replay\n')
            submitted, done, _ = after.partition('PASS outer submit rejected')
            rejection = ('intel_memory_owner: private RCS submit failed status=-2147483632 '
                         'stage=preflight diagnostic=36 setup=0 image_built=0 image_bound=0 '
                         'owner_faulted=0 retire_active=1')
            unused = rejection.replace("retire_active=1", "retire_active=0")
            if scenario == 95:
                if (marker or output.splitlines().count(unused) != 1 or rejection in output
                        or not output.index(unused) < output.index('buffer session reclaimed ')
                        < output.index(expected_end)):
                    raise RuntimeError("unexpected unused queue lifecycle")
            elif not marker or not done or submitted.splitlines() != [rejection] * 3:
                raise RuntimeError(f'unexpected submit lifecycle records: {submitted!r}')
            inspection = (cpu,
                          'PASS original VM ticket both clears through DW1361, '
                          '11 scratch sites, 7 required ranges',
                          'PASS original VM constants 596 external VS from DW1361, '
                          '597 heap PS, relocated indexed pairs verified')
            if any(before.splitlines().count(row) != 1 for row in inspection):
                raise RuntimeError(f'unexpected CPU frame inspection: {output!r}')
            stream = 'HOST frame classification prepared=1 reason=0 stage=36 status=0'
            check_frame_outcome(output, stream, scenario)
            prefix = 'intel_memory_owner: CPU frame shader queue=1 '
            found = [line[len(prefix):] for line in output.splitlines() if line.startswith(prefix)]
            expected = [
                'slot=0 offset=512 bytes=336 result=12 traced=1 instruction=192 opcode=91',
                'slot=1 offset=896 bytes=432 result=13 traced=1 instruction=0 opcode=97',
                'slot=2 offset=20032 bytes=432 result=12 traced=1 instruction=128 opcode=65',
                'slot=3 offset=20544 bytes=1040 result=8 traced=1 instruction=16 opcode=56',
                'slot=4 offset=23168 bytes=80 result=0 traced=0 instruction=0 opcode=0',
            ]
            if found != [expected[i] for i in (4, 2, 3, 0, 1)]:
                raise RuntimeError(f'unexpected frame shader reports: {found!r}')
        elif scenario == 67:
            result = subprocess.run([str(binary), str(scenario)], check=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            row = ("private RCS service team=32 session=4294967297 queue=4294967298 "
                   "transaction=363 sequence=5084 prepare_us=1 image_us=2 submit_us=3 "
                   "complete_us=4 release_us=5 cpu=1,2,0,3,1")
            expected = [row + " cache_valid=1 cache_us=1 cache_calls=1",
                        row + " cache_valid=0 cache_us=0 cache_calls=0"]
            if result.stdout.splitlines() != expected:
                raise RuntimeError(f"unexpected owner timing evidence: {result.stdout!r}")
            print(result.stdout, end="")
        elif scenario in (59, 60, 68):
            result = subprocess.run([str(binary), str(scenario)], check=True,
                                    stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True)
            check_reclamation(scenario, result.stdout)
            print(result.stdout, end="")
        else:
            subprocess.run([str(binary), str(scenario)], check=True)
    print(f"PASS host owner regression ({mode}), scenarios={len(scenarios)}")
    if 96 in scenarios:
        print("Frame outcome: production submission and modeled retirement, no physical GPU execution")


if __name__ == "__main__":
    main()
