#!/usr/bin/env python3
# SPDX-License-Identifier: MIT

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / "write_mesa_anv_build_note.py"
SPEC = importlib.util.spec_from_file_location("write_mesa_anv_build_note", SCRIPT)
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class BuildProvenanceTest(unittest.TestCase):
    def test_retrace_marker_required_even_across_input_blocks(self):
        marker = "RENKUOS_ANV_PATCH_0072_RETRACE_PUBLICATION"
        with tempfile.TemporaryDirectory() as temporary:
            library = Path(temporary) / "libvulkan_intel.so"
            previous = b"\0".join(m.encode() for m in MODULE.REQUIRED_MARKERS if m != marker)
            library.write_bytes(previous)
            with self.assertRaisesRegex(ValueError, marker):
                MODULE.build_note(library)
            library.write_bytes(previous.ljust(1024 * 1024 - 7, b"\0") + marker.encode())
            self.assertEqual(MODULE.missing_markers(library), [])

    def test_records_toolchain_cross_file_and_exact_anv_commands(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / "build"
            (build / "meson-info").mkdir(parents=True)
            (build / "meson-private").mkdir()
            target = build / "src/intel/vulkan/libvulkan_intel.so"
            target.parent.mkdir(parents=True)
            target.write_bytes(b"candidate DSO")
            compiler = root / "compiler"
            compiler.write_text("compiler test fixture\n", encoding="utf-8")
            cross = root / "cross.ini"
            cross.write_text("[binaries]\nc = 'compiler'\n", encoding="utf-8")
            (build / "build.ninja").write_text(
                "build src/intel/vulkan/libvulkan_intel.so: cpp_LINKER x.o\n"
                " LINK_ARGS = --sysroot=/sdk -shared -o libvulkan_intel.so\n\n",
                encoding="utf-8")
            (build / "compile_commands.json").write_text(json.dumps([{
                "directory": str(build),
                "file": "src/intel/vulkan/anv.c",
                "output": "src/intel/vulkan/libvulkan_intel.so.p/anv.c.o",
                "command": f"{compiler} --sysroot=/sdk -c anv.c",
            }]), encoding="utf-8")
            (build / "meson-info/intro-compilers.json").write_text(json.dumps({
                "host": {
                    "c": {"id": "gcc", "version": "13.3", "full_version": "gcc 13.3",
                          "exelist": [str(compiler)]},
                    "cpp": {"id": "gcc", "version": "13.3", "full_version": "g++ 13.3",
                            "exelist": [str(compiler)]},
                }
            }), encoding="utf-8")
            (build / "meson-info/intro-buildoptions.json").write_text("[]\n", encoding="utf-8")
            (build / "meson-private/cmd_line.txt").write_text(
                f"[properties]\ncross_file = {[str(cross)]!r}\n", encoding="utf-8")

            record = MODULE.build_provenance(build, target)
            self.assertEqual(record["host_toolchain"]["c"]["executable"], str(compiler))
            self.assertEqual(record["cross_file"]["path"], str(cross))
            self.assertEqual(len(record["anv_compile_commands"]), 1)
            self.assertIn("--sysroot=/sdk", record["anv_compile_commands"][0]["command"])
            self.assertIn(" LINK_ARGS = --sysroot=/sdk", record["anv_link_rule"][1])
            self.assertTrue(record["meson_target_library_sha256"])

            (build / "meson-private/cmd_line.txt").write_text(
                "[options]\nbuildtype = release\n", encoding="utf-8")
            native_record = MODULE.build_provenance(build, target)
            self.assertIsNone(native_record["cross_file"])

    def test_rejects_library_that_differs_from_meson_target_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / "build"
            (build / "meson-info").mkdir(parents=True)
            (build / "meson-private").mkdir()
            target = build / "src/intel/vulkan/libvulkan_intel.so"
            target.parent.mkdir(parents=True)
            target.write_bytes(b"built DSO")
            supplied = root / "other.so"
            supplied.write_bytes(b"different DSO")
            (build / "build.ninja").write_text(
                "build src/intel/vulkan/libvulkan_intel.so: cpp_LINKER x.o\n"
                " LINK_ARGS = -shared\n\n", encoding="utf-8")
            (build / "compile_commands.json").write_text(json.dumps([{
                "directory": str(build), "file": "anv.c",
                "output": "src/intel/vulkan/libvulkan_intel.so.p/anv.c.o",
                "command": "cc -c anv.c",
            }]), encoding="utf-8")
            compiler = Path(__import__("sys").executable).resolve()
            (build / "meson-info/intro-compilers.json").write_text(json.dumps({
                "host": {
                    language: {"id": "gcc", "version": "test", "full_version": "test",
                               "exelist": [str(compiler)]}
                    for language in ("c", "cpp")
                }
            }), encoding="utf-8")
            (build / "meson-info/intro-buildoptions.json").write_text("[]\n", encoding="utf-8")
            cross = root / "cross.ini"
            cross.write_text("[binaries]\n", encoding="utf-8")
            (build / "meson-private/cmd_line.txt").write_text(
                f"[properties]\ncross_file = {[str(cross)]!r}\n", encoding="utf-8")

            with self.assertRaisesRegex(ValueError, "differs from the DSO"):
                MODULE.build_provenance(build, supplied)

    def test_rejects_incomplete_meson_build_provenance(self):
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(ValueError, "missing build.ninja"):
                library = Path(temporary) / "libvulkan_intel.so"
                library.write_bytes(b"stub")
                MODULE.build_provenance(temporary, library)


if __name__ == "__main__":
    unittest.main()
