#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the Intel GTT and render failure-record paths without PCI or kernel I/O."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

tests = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
default_source = next((parent for parent in tests.parents
                       if (parent / "headers/private/graphics/intel_extreme").is_dir()), None)
parser.add_argument("--source", type=Path, default=default_source,
                    required=default_source is None)
parser.add_argument("--driver-source", type=Path)
parser.add_argument("--sanitize", choices=("address", "undefined"))
args = parser.parse_args()
source = args.source.resolve()
drivers = (args.driver_source or source).resolve()
intel = Path("src/add-ons/kernel/drivers/graphics/intel_extreme")
gart = Path("src/add-ons/kernel/busses/agp_gart")
abi = source / "headers/private/graphics/intel_extreme"
driver = (drivers / intel / "render_device.cpp").read_text()
mapping = (drivers / gart / "intel_gart.cpp").read_text()
device = (abi / "intel_extreme.h").read_text()


def function(name):
    signature = driver.index("\n" + name + "(")
    start = driver.rindex("\nstatic ", 0, signature)
    end = driver.index("\n}", signature) + 2
    return driver[start:end]


with tempfile.TemporaryDirectory() as name:
    build = Path(name)
    start = driver.index("struct intel_render_client {")
    end = driver.index("\n};", start) + 3
    (build / "client.inc").write_text(driver[start:end])
    (build / "hooks.inc").write_text("\n".join(map(function, (
        "find_render_device", "render_device_open", "render_device_close",
        "render_device_free", "render_queue_ioctl"))))
    start = mapping.index("\n\t// TODO: Review the pre-")
    end = mapping.index("\n\tinfo.gtt_entries", start)
    (build / "gtt_base.inc").write_text(mapping[start:end])
    constants = device[device.index("#define INTEL_FAMILY_MASK"):device.index("#define INTEL_MODEL_ALDM")]
    model = device.index("struct DeviceType {")
    (build / "device_type.inc").write_text(constants + "\n" + device[model:device.index("\n};", model) + 3])
    (build / "OS.h").write_text("")
    (build / "module.h").write_text("#pragma once\nstruct module_info {};\n")
    (build / "SupportDefs.h").write_text("""#pragma once
#include <cstdint>
using uint64 = uint64_t;
using uint32 = uint32_t;
using int32 = int32_t;
using status_t = int;
using team_id = int;
using area_id = int;
using addr_t = uintptr_t;
""")
    subprocess.run([
        os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra",
        *(["-no-pie", "-fsanitize=" + args.sanitize, "-fno-sanitize-recover=all"] if args.sanitize else []),
        "-Werror", "-pthread", "-I", str(build), "-I", str(abi),
        "-I", str(source / gart), str(source / intel / "RenderDeviceAbi.cpp"),
        str(tests / "intel_render_client_host_test.cpp"), "-o", str(build / "test"),
    ], check=True)
    subprocess.run([str(build / "test")], check=True)
