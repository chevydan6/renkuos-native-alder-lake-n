#!/usr/bin/env python3
"""Replay the captured RM005 schedule and follow its recorded attachment and window references."""
import argparse
import hashlib
import json
import struct
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXTURE = HERE / "fixtures/v90"
BATCH_HASH = "2e6c533a5530dc938b7b6e2a1f80ce7330c309404dfa7a00b6ee9c6c0d8c2ed3"
STATE_HASH = "8309d1c987676d6a7fdc2d2c96b6eca197e528a1fc8d7bc2d348ffad4d783831"
SURFACE_BASE = 0xc0050000
EXPECTED_SITES = [250, 466, 701, 926, 1137, 1163]
EXPECTED_FLUSHES = [257, 503, 711, 963]


def require(value, message):
    if not value:
        raise ValueError(message)


def inspect_regions(ops, memory, vm_spans):
    """Independent oracle over captured little-endian indirect words."""
    def read(address, size):
        require(any(lo <= address and address + size <= lo + n for lo, n in vm_spans),
                f"unmapped indirect interval at {address:#x}")
        data = memory.get(address)
        require(data is not None and len(data) == size, f"missing indirect state at {address:#x}")
        return data

    def view(pointer):
        desc = struct.unpack("<16I", read(SURFACE_BASE + pointer, 64))
        require((desc[0] >> 18) & 0x3ff == 199, "unexpected surface format")
        base = (desc[8] | (desc[9] << 32)) & ((1 << 48) - 1)
        width = (desc[2] & 0x3fff) + 1
        height = ((desc[2] >> 16) & 0x3fff) + 1
        pitch = (desc[3] & 0x3ffff) + 1
        require(any(lo <= base and base + pitch * height <= lo + n for lo, n in vm_spans),
                "surface footprint exceeds captured mapping")
        return base, width, height, pitch

    targets = []
    for site, clear, count, table_offset, viewport, scissor in ops:
        table = struct.unpack(f"<{count}I", read(SURFACE_BASE + table_offset, 4*count))
        targets.append([view(word) if word else None for word in table])
    require([row[0] for row in ops] == EXPECTED_SITES, "primitive sites or order changed")
    require([row[1] for row in ops] == [1,1,0,1,0,0], "clear geometry classification changed")
    require([row[2] for row in ops] == [1,1,2,1,3,3], "incorrect per-draw table sizes")
    scene_a = (0xeffefbe00000, 512, 384, 2048)
    scene_b = (0xeffefbec0000, 512, 384, 2048)
    window = (0xeffefff70000, 256, 256, 1024)
    require(targets[:3] == [[scene_a], [scene_b], [scene_a, scene_b]],
            "scene outputs must match both distinct preceding clears")
    require(targets[3:] == [[window], [window,None,scene_a], [window,None,scene_b]],
            "each presentation draw must sample its own scene output into the cleared window")
    for i, x, width, height in [(2,0,512,384), (4,0,128,256), (5,128,128,256)]:
        viewport = struct.unpack("<16f", read(ops[i][4],64))
        require(viewport[:6] == (width/2,height/2,1,x+width/2,height/2,0)
                and viewport[12:] == (x,x+width-1,0,height-1),
                f"viewport bounds disagree at draw {EXPECTED_SITES[i]}")
        rectangle = struct.unpack("<4H", read(ops[i][5],8))
        require(rectangle == (x,0,x+width-1,height-1),
                f"scissor bounds disagree at draw {EXPECTED_SITES[i]}")
    return targets


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--owner-root",type=Path,required=True)
    p.add_argument("--build-dir",type=Path,required=True)
    p.add_argument("--legacy-owner",action="store_true",help="build against the frozen V90 API")
    p.add_argument("--expect-v90-rejection",action="store_true",help="require rejection at dword 466")
    p.add_argument("--sanitizer",choices=("address","undefined"))
    args = p.parse_args()
    args.build_dir.mkdir(parents=True,exist_ok=True)
    exe = args.build_dir.resolve()/"rm005-staged-replay"
    flags = ["-std=c++17","-Wall","-Wextra","-Wno-unused-parameter"]
    if args.legacy_owner:
        flags.append("-DRM005_LEGACY_OWNER")
    if args.sanitizer:
        flags += ["-g", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all", "-fsanitize="+args.sanitizer]
    owner = args.owner_root/"src/add-ons/kernel/bus_managers/intel_memory_owner"
    subprocess.run(["c++",*flags,"-I",owner,HERE/"intel_n100_rm005_staged_replay.cpp","-o",exe],check=True)
    state = (FIXTURE/"rm005-state.json").read_bytes()
    require(hashlib.sha256(state).hexdigest() == STATE_HASH, "indirect state hash")
    recorded = json.loads(state)
    raw = (FIXTURE/"rm005.bin").read_bytes()
    require(hashlib.sha256(raw).hexdigest() == recorded["batch_sha256"] == BATCH_HASH, "batch hash")
    spans = [(int(a,0),n) for a,n in recorded["vm_spans"]]
    memory = {int(a,0):bytes.fromhex(s) for a,s in recorded["indirect_le"].items()}
    lines = [(int(recorded["batch_gpu"],0),int(recorded["scratch_gpu"],0)),*spans]
    vm = "".join(f"{a} {b}\n" for a,b in lines)

    def replay(data, mode="dual"):
        path = args.build_dir/"replay-input.bin"
        path.write_bytes(data)
        rows = subprocess.check_output([exe,path,mode],text=True,input=vm).splitlines()
        result = [int(v) for v in rows[0].split()[1:]]
        ops = [[int(v) for v in row.split()[1:]] for row in rows if row.startswith("draw ")]
        flushes = [[int(v) for v in row.split()[1:]] for row in rows if row.startswith("flush ")]
        return result,ops,flushes

    def edit(dword, values):
        changed = bytearray(raw)
        struct.pack_into(f"<{len(values)}I", changed, 4*dword, *values)
        return changed

    red = [6,466,0x7b000005,0]
    require(replay(raw,"legacy")[0] == red, "ordinary two-pass mode changed its V90 rejection")
    result,ops,flushes = replay(raw)
    print("raw schedule", result,flush=True)
    if args.expect_v90_rejection:
        require(result == red, "expected the original V90 result")
        return
    require(result == [0,0,0,6], "expected six operations and a successful analyzer result")
    inspect_regions(ops,memory,spans)
    require(flushes == [[1,v] for v in EXPECTED_FLUSHES], "missing or reordered barriers")
    for offset,site in zip(EXPECTED_FLUSHES,[466,701,926,1137]):
        outcome,_,_ = replay(edit(offset,[0]*6))
        require(outcome[0]!=0 and outcome[1]==site and outcome[3]==0,
                f"removed barrier at {offset} must invalidate draw {site}")
    outcome,_,_ = replay(edit(1163,[0]*10))
    require(outcome[0]!=0 and outcome[3]==0, "missing right draw accepted")
    # The analyzer tracks command references; payload identities and rectangles
    # are independently checked here against captured indirect state.
    for field,value,expected in [(1158,0x80,"presentation draw"), (1148,0x58440,"viewport"),
                                 (1152,0x58480,"scissor")]:
        outcome,mutant,_ = replay(edit(field,[value]))
        if outcome[0]!=0:
            require(outcome[3]==0,"partial schedule returned for invalid mutant")
            continue
        try:
            inspect_regions(mutant,memory,spans)
        except ValueError as e:
            require(expected in str(e), str(e))
        else:
            raise ValueError(f"undetected captured-reference substitution at dword {field}")
    alias = dict(memory)
    address = SURFACE_BASE+0x40
    alias[address] = alias[address][:4]*2
    try:
        inspect_regions(ops,alias,spans)
    except ValueError as e:
        require("both distinct preceding clears" in str(e), str(e))
    else:
        raise ValueError("both scene outputs incorrectly resolved to attachment zero")
    print("PASS two scene clears, dual attachment draw, window clear, left/right presentation and controls")


if __name__ == "__main__":
    main()
