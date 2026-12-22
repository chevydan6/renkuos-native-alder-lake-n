#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host link against an existing x86-64 Haiku Mesa build, using no device."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def check(build, work):
    root = Path(__file__).resolve().parent
    objects = build / "src/intel/vulkan/libanv_common.a.p"
    commands = json.loads((build / "compile_commands.json").read_text())
    entry, = [e for e in commands if e["file"].endswith("/renkuos/anv_kmd_backend.c")]
    mode = os.environ.get("SANITIZER", "")
    if mode not in ("", "address", "undefined"):
        raise ValueError(mode)
    flags = ["-fsanitize=" + mode, "-fno-sanitize-recover=all"] if mode else []

    def compile_object(source, file, out):
        args = shlex.split(source["command"])
        subprocess.run(args[:args.index("-MD")] + flags + ["-o", out, "-c", file],
                       cwd=build, check=True)

    compile_object(entry, root / "probe.c", work / "probe.o")
    backend = objects / "renkuos_anv_kmd_backend.c.o"
    chain = objects / "anv_batch_chain.c.o"
    if mode:
        # Recompile both real Mesa objects with instrumentation outside the build.
        batch, = [e for e in commands if e["file"].endswith("/vulkan/anv_batch_chain.c")]
        backend, chain = work / "instrumented.o", work / "chain.o"
        compile_object(entry, entry["file"], backend)
        compile_object(batch, batch["file"], chain)
    subprocess.run(["objcopy", "--globalize-symbol=renkuos_queue_exec_locked",
                    backend, work / "backend.o"], check=True)
    subprocess.run(["gcc", "-no-pie", "-Wl,--gc-sections,-z,noexecstack", *flags,
                    "-o", "probe", "probe.o", "backend.o", chain,
                    build / "src/util/libmesa_util.a.p/u_vector.c.o", root / "stubs.c", "-lm"],
                   cwd=work, check=True)
    for trace in (False, True):
        env = dict(os.environ)
        env.pop("RENKUOS_ANV_TRACE", None)
        if trace:
            env["RENKUOS_ANV_TRACE"] = "1"
        cases = [(2, 1, 0, 16, 0, "empty")]
        for count, bos, total, linear in [
            (2045, 1, 8184, 8184),
            (2046, 2, 8200, 8192),
            (16384, 5, 65592, 65560),
            (23970, 5, 95932, 95896),
            (150000, 8, 600088, 600032),
            (223773, 8, 895180, 895112),
            (262117, 8, 1048560, 1048504),
            (262119, 9, 1048576, 1048512),
        ]:
            for case in ("ok", "missing"):
                cases.append((count, 0, bos, total, linear, case))
        for case in ("public", "target", "opcode", "alias", "size", "tail",
                     "secondary", "range", "oom"):
            cases.append((23970, 0, 5, 95932, 0, case))
        cases.append((262121, 0, 9, 1048584, 0, "oversize"))
        reasons = {
            "target": ("target", 0, 95932), "opcode": ("opcode", 0, 95932),
            "alias": ("alias_handle", 1, 8188), "size": ("size", 5, 95932),
            "tail": ("terminator", 4, 95932), "secondary": ("level", 0, 0),
            "range": ("range", 0, 0), "oversize": ("limit", 8, 1048576),
        }
        for count, empty, bos, total, linear, case in cases:
            proc = subprocess.run(["./probe", str(count), str(empty), case],
                                  cwd=work, env=env, capture_output=True, text=True)
            if proc.returncode:
                raise RuntimeError((count, trace, case, proc.returncode, proc.stderr, proc.stdout))
            ended, = [s for s in proc.stdout.splitlines() if s.startswith("ended ")]
            if not ended.endswith(f" total={total}"):
                raise RuntimeError((count, trace, total, ended))
            expected = ""
            if trace and case in ("empty", "public"):
                expected = (f"RenkuOS ANV reject reason=batch_count queue=1 batch_bos={bos} "
                            f"anv_total_batch_size={total} result=-8 "
                            "RENKUOS_ANV_PATCH_0073_BATCH_COUNT\n")
            if trace and linear:
                expected = ("RenkuOS ANV ioctl opcode=0x91504e4e begin\n"
                            "RenkuOS ANV ioctl opcode=0x91504e4e end status=0\n")
            if trace and bos > 1 and case != "public":
                if case in reasons:
                    reason, index, checked = reasons[case]
                    lengths = ("8192,8192,16384,32768,65536,131072,262144,524288,8"
                               if case == "oversize" else "8188,8192,16384,32768,30400")
                    reported = total + 4 if case == "size" else total
                    expected += ("RENKUOS_ANV_PATCH_0081_BOUNDED_PRIMARY\n"
                                 "RENKUOS_ANV_PATCH_0080_SUBMISSION_DIAGNOSTICS\n"
                                 f"RenkuOS ANV join reject reason={reason} index={index} "
                                 f"checked={checked} total={reported} limit=1048576 lengths={lengths}\n")
                result = {"ok": 0, "missing": -4, "oom": -2}.get(case, -8)
                expected += (f"RenkuOS ANV linear batch_bos={bos} bytes={linear} result={result}"
                             " RENKUOS_ANV_PATCH_0074_LINEAR_PRIMARY\n")
            if proc.stderr != expected:
                raise RuntimeError((count, trace, expected, proc.stderr))
            print(f"pass trace={trace} dwords={count} empty={empty} case={case}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(sys.argv[1]).resolve(), Path(tmp))
