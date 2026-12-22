#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the owner reapers with real queue handles and simulated OS releases."""
import os
from pathlib import Path
import subprocess
import tempfile

tests = Path(__file__).resolve().parent
owner = tests.parents[5] / "src/add-ons/kernel/bus_managers/intel_memory_owner"
source = (owner / "NativeBufferObjects.inc").read_text()
source += (owner / "render/RenderQueueDrawRelease.inc").read_text()
names = ("RenderQueueUnbindOwnerSegments", "RenderQueueDeleteDrawAreaLocked", "RenderQueueReleaseArenaLocked",
         "RenderBufferReapQueueStorageLocked", "RenderBufferReleaseVmPinChargeLocked",
         "ReapClosedRenderBufferSessionsLocked", "FindRenderBufferSessionLocked",
         "RenderPrivateQueueCloseSession", "RenderBufferClose", "ValidateRenderBufferSessionLocked")
with tempfile.TemporaryDirectory() as name:
    build = Path(name)
    bodies = []
    for symbol in names:
        start = source.index("\n" + symbol + "(")
        start = source.rindex("static ", 0, start)
        end = source.index("\n}", source.index("\n" + symbol + "(", start)) + 2
        bodies.append(source[start:end])
    # Exercise the exact handoff after successful GPU retirement. The host
    # supplies the prior and current contexts, not GPU completion evidence.
    start = source.index("\n\tif (sRenderQueuePriorStorage != NULL\n\t\t&& sRenderQueuePriorStorage != request.storage)")
    bodies.append("static bool FinishRetirement(Request request) {" +
                  source[start:source.index("\n}", start) + 2])
    start = source.index("struct LifecycleReceipt {")
    end = source.index("} lifecycleReceipt;", start) + len("} lifecycleReceipt;")
    (build / "receipt.inc").write_text(source[start:end])
    (build / "reapers.inc").write_text("\n\n".join(bodies))
    sanitizer = os.environ.get("SANITIZER", "address,undefined")
    flags = ["-fsanitize=" + sanitizer, "-fno-sanitize-recover=all"] if sanitizer else []
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra",
                    "-Werror", *flags,
                    "-I", str(owner), "-I", str(build), str(tests / "intel_n100_deferred_close_host_test.cpp"),
                    "-o", str(build / "test")], check=True)
    subprocess.run([str(build / "test")], check=True)
    # Retry a partial leased release through the actual unleased helper
    # with the client VM implementation and an unpublished root.
    (build / "owner_unbind.inc").write_text(bodies[names.index("RenderQueueUnbindOwnerSegments")])
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra",
                    "-Werror", *flags, "-DN100_OWNER_UNBIND_TEST",
                    "-I", str(owner), "-I", str(build), str(tests / "intel_n100_client_vm_test.cpp"),
                    "-o", str(build / "vm")], check=True)
    subprocess.run([str(build / "vm")], check=True)
