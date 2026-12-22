#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile unchanged production VM_BIND bodies with a real VM and host backend.

Only OS/session lookup, locks, physical-memory information and device callbacks
are shimmed. No kernel module, GPU, or actual memory pinning is invoked.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess


def function(source, name):
    signature = source.index("\n" + name + "(")
    start = source.rfind("\nstatic ", 0, signature) + 1
    end = source.index("\n}\n", signature) + 3
    if start == 0:
        raise ValueError("missing production declaration: " + name)
    return source[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path, help="fresh output directory")
    parser.add_argument("--source-root", type=Path,
                        default=Path(__file__).resolve().parents[6])
    parser.add_argument("--sanitize", choices=("address", "undefined"))
    args = parser.parse_args()
    output = args.build_dir.resolve()
    output.mkdir(parents=True, exist_ok=False)
    owner = args.source_root.resolve() / "src/add-ons/kernel/bus_managers/intel_memory_owner"
    snapshot = output / "owner"
    shutil.copytree(owner, snapshot)
    source = (snapshot / "NativeBufferObjects.inc").read_text()
    names = ("RenderBufferPhysicalBytes", "RenderBufferReleaseVmPinChargeLocked",
             "RenderBufferVmBind", "RenderBufferVmUnbind")
    extracted = "\n".join(function(source, name) for name in names)
    (output / "vm_bind_budget_production.inc").write_text(extracted)
    tests = Path(__file__).resolve().parent
    harness = output / "intel_n100_vm_bind_budget_host_test.cpp"
    shutil.copy2(tests / harness.name, harness)
    flags = ["-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror"]
    if args.sanitize:
        flags += ["-fsanitize=" + args.sanitize, "-fno-sanitize-recover=all",
                  "-fno-omit-frame-pointer"]
    binary = output / "vm-bind-budget-test"
    subprocess.run([os.environ.get("CXX", "c++"), *flags, "-I", str(snapshot),
                    str(harness), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
    relevant = ("NativeBufferObjects.inc", "IntelN100ClientVm.h",
                "IntelN100PinnedPages.h", "IntelN100PinnedVmBudget.h")
    report = dict(status="PASS", sanitizer=args.sanitize or "normal",
                  source_root=str(args.source_root.resolve()),
                  functions=list(names), scope="host production-function regression; no hardware",
                  source_sha256={name: hashlib.sha256((snapshot / name).read_bytes()).hexdigest()
                                 for name in relevant})
    (output / "result.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
