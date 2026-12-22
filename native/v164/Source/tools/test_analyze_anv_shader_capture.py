#!/usr/bin/env python3
import hashlib
import importlib.util
import io
import json
import re
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path


TOOL = Path(__file__).with_name("analyze_anv_shader_capture.py")
SPEC = importlib.util.spec_from_file_location("analyze_capture", TOOL)
MODULE = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MODULE
SPEC.loader.exec_module(MODULE)
FIXTURES = TOOL.parents[1] / "src/tests/add-ons/kernel/drivers/graphics"


def c_array(name, header_name="intel_n100_rm001_r7_shader_fixture.h"):
    header = (FIXTURES / header_name).read_text()
    match = re.search(
        rf"static const (?:unsigned char|uint8_t) {name}\[(\d*)\] = \{{(.*?)\}};",
        header, re.S)
    if not match:
        raise AssertionError(f"fixture {name} not found")
    data = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]{2})", match.group(2)))
    if match.group(1) and len(data) != int(match.group(1)):
        raise AssertionError(f"fixture {name} has inconsistent size")
    return data


class AnalyzeCaptureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="rm006-capture-tests-")
        cls.analyzer = Path(cls.temp.name) / "shader-policy-cli"
        MODULE.compile_analyzer(cls.analyzer)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.temp_run = tempfile.TemporaryDirectory(prefix="capture-run-")
        self.root = Path(self.temp_run.name)
        self.capture = self.root / "capture"
        self.capture.mkdir()

    def tearDown(self):
        self.temp_run.cleanup()

    def make_capture(self, programs=None, summary_data=None):
        if programs is None:
            programs = [("vs", "0x0000000300000180", c_array("kN100R7PresentVertex")),
                ("fs", "0x0000000300000100", c_array("kN100R7ClearFragment"))]
        archive_name = "fixture.anv-shaders.mda.tar"
        archive_prefix = archive_name[:-4]
        uploads = []
        archive_path = self.capture / archive_name
        with tarfile.open(archive_path, mode="w") as archive:
            for name, payload in ((f"{archive_prefix}/mesa.txt", b"mesa fixture\n"),
                    (f"{archive_prefix}/ANV_SHADER_CAPTURE_0064.marker",
                        b"RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD")):
                info = tarfile.TarInfo(name)
                info.size = len(payload)
                archive.addfile(info, io.BytesIO(payload))
            if summary_data is not None:
                info = tarfile.TarInfo(
                    f"{archive_prefix}/ANV_SHADER_CAPTURE_0068.summary")
                info.size = len(summary_data)
                archive.addfile(info, io.BytesIO(summary_data))
            for i, (stage, va, payload) in enumerate(programs):
                source_id = f"{i + 1:016x}"
                filename = f"0x{source_id}-{stage}-u{va[2:]}-n{len(payload)}.bin"
                member = f"{archive_prefix}/{filename}"
                info = tarfile.TarInfo(member)
                info.size = len(payload)
                archive.addfile(info, io.BytesIO(payload))
                uploads.append({
                    "archive": archive_name,
                    "member": member,
                    "evidence_class": "anv_post_relocation_shader_heap_upload_input",
                    "source_hash": source_id,
                    "stage": stage,
                    "shader_heap_gpu_va": va,
                    "declared_byte_size": len(payload),
                    "byte_size": len(payload),
                    "sha256": hashlib.sha256(payload).hexdigest(),
                })
        archive_bytes = archive_path.read_bytes()
        record = {
            "schema": MODULE.SCHEMA,
            "evidence_class": MODULE.EVIDENCE,
            "candidate_id": "synthetic-candidate",
            "run_id": "synthetic-run",
            "workload": "RM006",
            "frame_label": "frame0",
            "owner_runtime_sha256": "1" * 64,
            "anv_runtime_sha256": "2" * 64,
            "runtime_manifest_sha256": "3" * 64,
            "application_log_sha256": "4" * 64,
            "capture_indexer_sha256": "5" * 64,
            "capture_procedure_sha256": "6" * 64,
            "anv_capture_patch_sha256": "7" * 64,
            "anv_capture_marker_present": True,
            "mda_prefix": "fixture",
            "archives": [{"name": archive_name, "size": len(archive_bytes),
                "sha256": hashlib.sha256(archive_bytes).hexdigest()}],
            "shader_uploads": uploads,
        }
        index_path = self.root / "capture-index.json"
        index_path.write_text(json.dumps(record), encoding="utf-8")
        return index_path, archive_path, record

    @staticmethod
    def make_summary(attempted=2, captured=2, byte_count=None, skipped=0,
            write_errors=0, complete=1, marker=None):
        if byte_count is None:
            byte_count = (len(c_array("kN100R7PresentVertex"))
                + len(c_array("kN100R7ClearFragment")))
        if marker is None:
            marker = MODULE.MDA_UPLOAD_SUMMARY_MARKER.decode("ascii")
        return (f"{marker}\n"
            f"attempted={attempted}\n"
            f"captured={captured}\n"
            f"bytes={byte_count}\n"
            f"skipped={skipped}\n"
            f"write_errors={write_errors}\n"
            f"complete={complete}\n").encode("ascii")

    def append_unindexed_upload(self, index_path, archive_path, record):
        old_bytes = archive_path.read_bytes()
        buffer = io.BytesIO()
        archive_name = record["archives"][0]["name"]
        prefix = archive_name[:-4]
        extra_payload = c_array("kN100R7PresentFragment")
        extra_name = f"{prefix}/0x0000000300000ec0-fs-u9999999999999999-n{len(extra_payload)}.bin"
        with tarfile.open(fileobj=io.BytesIO(old_bytes), mode="r:") as source:
            with tarfile.open(fileobj=buffer, mode="w:") as output:
                for member in source:
                    info = tarfile.TarInfo(member.name)
                    info.size = member.size
                    data = source.extractfile(member)
                    output.addfile(info, data)
                info = tarfile.TarInfo(extra_name)
                info.size = len(extra_payload)
                output.addfile(info, io.BytesIO(extra_payload))
        new_bytes = buffer.getvalue()
        archive_path.write_bytes(new_bytes)
        record["archives"][0]["size"] = len(new_bytes)
        record["archives"][0]["sha256"] = hashlib.sha256(new_bytes).hexdigest()
        index_path.write_text(json.dumps(record), encoding="utf-8")

    def append_duplicate_summary(self, index_path, archive_path, record, summary_data):
        old_bytes = archive_path.read_bytes()
        buffer = io.BytesIO()
        archive_name = record["archives"][0]["name"]
        prefix = archive_name[:-4]
        with tarfile.open(fileobj=io.BytesIO(old_bytes), mode="r:") as source:
            with tarfile.open(fileobj=buffer, mode="w:") as output:
                for member in source:
                    info = tarfile.TarInfo(member.name)
                    info.size = member.size
                    data = source.extractfile(member)
                    output.addfile(info, data)
                info = tarfile.TarInfo(f"{prefix}/ANV_SHADER_CAPTURE_0068.summary")
                info.size = len(summary_data)
                output.addfile(info, io.BytesIO(summary_data))
        new_bytes = buffer.getvalue()
        archive_path.write_bytes(new_bytes)
        record["archives"][0]["size"] = len(new_bytes)
        record["archives"][0]["sha256"] = hashlib.sha256(new_bytes).hexdigest()
        index_path.write_text(json.dumps(record), encoding="utf-8")

    def test_valid_vertex_and_fragment_are_fully_analyzed(self):
        index, _, _ = self.make_capture()
        result = MODULE.analyze_index(index, self.capture, self.analyzer)
        self.assertEqual(result["analyzed_program_count"], 2)
        self.assertEqual(result["analyzed_upload_count"], 2)
        self.assertFalse(result["capture_completeness_verified"])
        self.assertFalse(result["archive_capture_summaries"][0]["verified"])
        self.assertFalse(result["physical_claim"])
        self.assertEqual([entry["stage"] for entry in result["programs"]], ["vs", "fs"])
        self.assertTrue(all(entry["full_program_boundary"]
            and entry["analysis"]["program_bytes"] == entry["byte_size"]
            for entry in result["programs"]))

    def test_analyzes_observed_39_uploads_within_0070_cap(self):
        payload = c_array("kN100R7ClearFragment")
        programs = [
            ("fs", f"0x{0x300000100 + index * 0x100:016x}", payload)
            for index in range(39)
        ]
        byte_count = len(payload) * len(programs)
        summary = self.make_summary(
            attempted=39, captured=39, byte_count=byte_count)
        index, _, _ = self.make_capture(programs, summary_data=summary)
        result = MODULE.analyze_index(index, self.capture, self.analyzer)
        self.assertEqual(result["analyzed_upload_count"], 39)
        self.assertTrue(result["capture_completeness_verified"])

    def test_reconstructed_scene_and_r7_presentation_programs(self):
        # These are host fixtures only: V81T scene code is reconstructed from
        # disassembly; R7 clear/presentation code is retained but used here as
        # a later-workload surrogate.
        programs = [
            ("fs", "0x0000000300000100",
                c_array("kN100R7ClearFragment")),
            ("vs", "0x0000000300000180",
                c_array("kRm006V81tVertexProgram", "rm006_v81t_vertex_fixture.h")),
            ("fs", "0x0000000300000500",
                c_array("kV81TRm006Fragment", "rm006_fragment_fixture.h")),
            ("vs", "0x0000000300000d80",
                c_array("kN100R7PresentVertex")),
            ("fs", "0x0000000300000ec0",
                c_array("kN100R7PresentFragment")),
        ]
        index, _, _ = self.make_capture(programs)
        result = MODULE.analyze_index(index, self.capture, self.analyzer)
        self.assertEqual(result["analyzed_program_count"], 5)
        self.assertFalse(result["capture_completeness_verified"])
        self.assertEqual([entry["analysis"]["stage"] for entry in result["programs"]],
            ["fs", "vs", "fs", "vs", "fs"])
        self.assertEqual([entry["analysis"]["program_bytes"] for entry in result["programs"]],
            [80, 848, 2128, 320, 128])

    def test_0068_summary_verifies_exact_upload_count_and_bytes(self):
        summary = self.make_summary()
        index, _, _ = self.make_capture(summary_data=summary)
        result = MODULE.analyze_index(index, self.capture, self.analyzer)
        self.assertTrue(result["capture_completeness_verified"])
        archive_summary = result["archive_capture_summaries"][0]
        self.assertTrue(archive_summary["verified"])
        self.assertEqual(archive_summary["summary_marker"],
            "RENKUOS_ANV_UPLOAD_CAPTURE_SUMMARY_0068")
        self.assertEqual(archive_summary["upload_count"], 2)
        self.assertEqual(archive_summary["upload_bytes"],
            len(c_array("kN100R7PresentVertex"))
            + len(c_array("kN100R7ClearFragment")))
        self.assertEqual(archive_summary["summary"]["complete"], 1)

    def test_0068_summary_must_match_counts_and_zero_failure_fields(self):
        invalid = [
            self.make_summary(attempted=3),
            self.make_summary(captured=1),
            self.make_summary(byte_count=1),
            self.make_summary(skipped=1),
            self.make_summary(write_errors=1),
            self.make_summary(complete=0),
            self.make_summary(marker="WRONG_0068_SUMMARY_MARKER"),
            self.make_summary() + b"captured=2\n",
            self.make_summary()[:-1],
        ]
        for number, summary in enumerate(invalid):
            with self.subTest(number=number):
                index, _, _ = self.make_capture(summary_data=summary)
                with self.assertRaises(ValueError):
                    MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_0068_summary_must_be_unique(self):
        summary = self.make_summary()
        index, archive, record = self.make_capture(summary_data=summary)
        self.append_duplicate_summary(index, archive, record, summary)
        with self.assertRaisesRegex(ValueError, "duplicate 0068"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_accepts_contiguous_dispatch_kernels_with_zero_64_byte_gap(self):
        first = c_array("kN100R7ClearFragment")
        second = c_array("kN100R7PresentFragment")
        payload = first + bytes(128 - len(first)) + second
        index, _, _ = self.make_capture([("fs", "0x0000000300000100", payload)])
        result = MODULE.analyze_index(index, self.capture, self.analyzer)
        analysis = result["programs"][0]["analysis"]
        self.assertEqual(analysis["program_count"], 2)
        self.assertEqual(analysis["alignment_padding_bytes"], 48)
        self.assertEqual(analysis["program_bytes"] + analysis["alignment_padding_bytes"],
            len(payload))
        self.assertEqual([program["offset"] for program in analysis["programs"]], [0, 128])

    def test_independently_rechecks_reported_kernel_ranges(self):
        valid = dict(stage="fs", uploaded_bytes=80, program_bytes=32,
            alignment_padding_bytes=48, program_count=2, fully_classified=True,
            programs=[dict(offset=0, program_bytes=16, instruction_count=1),
                dict(offset=64, program_bytes=16, instruction_count=1)])
        def check(report, data=bytes(80)):
            with patch.object(MODULE.subprocess, "run") as process:
                process.return_value.returncode = 0
                process.return_value.stdout = json.dumps(report).encode()
                MODULE.analyze_upload("analyzer", "fs", data)
        check(valid)
        for field, value in [("offset", 16), ("program_bytes", 32),
                ("instruction_count", 0)]:
            with self.subTest(field=field), self.assertRaises(ValueError):
                check(dict(valid, programs=[dict(valid["programs"][0],
                    **{field: value}), valid["programs"][1]]))
        with self.assertRaises(ValueError):
            check(valid, bytes(16) + b"x" + bytes(63))
        with self.assertRaises(ValueError):
            check(dict(valid, program_bytes=48, alignment_padding_bytes=32))
        with self.assertRaises(ValueError):
            check(dict(valid, program_count=1, programs=[valid["programs"][0]],
                program_bytes=16, alignment_padding_bytes=64))

    def test_rejects_nonzero_inter_dispatch_padding(self):
        first = c_array("kN100R7ClearFragment")
        second = c_array("kN100R7PresentFragment")
        payload = first + b"x" + bytes(127 - len(first)) + second
        index, _, _ = self.make_capture([("fs", "0x0000000300000100", payload)])
        with self.assertRaisesRegex(ValueError, "analyzer rejected"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_more_fragment_programs_than_mesa_emits(self):
        first = c_array("kN100R7ClearFragment")
        variant = c_array("kN100R7PresentFragment")
        payload = first + bytes(128 - len(first)) + variant * 3
        index, _, _ = self.make_capture([("fs", "0x0000000300000100", payload)])
        with self.assertRaisesRegex(ValueError, "program_count_exceeds_bound=3"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_fails_closed_without_archive_or_uploads(self):
        index, archive, record = self.make_capture()
        archive.unlink()
        with self.assertRaisesRegex(ValueError, "missing or not a regular file"):
            MODULE.analyze_index(index, self.capture, self.analyzer)
        index, archive, record = self.make_capture()
        record["shader_uploads"] = []
        index.write_text(json.dumps(record), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "no shader uploads"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_missing_or_unindexed_archive_uploads(self):
        index, archive, record = self.make_capture()
        record["shader_uploads"].pop()
        index.write_text(json.dumps(record), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "shader upload set disagrees"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

        index, archive, record = self.make_capture()
        self.append_unindexed_upload(index, archive, record)
        with self.assertRaisesRegex(ValueError, "shader upload set disagrees"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_archive_hash_and_upload_content_mismatch(self):
        index, archive, record = self.make_capture()
        archive.write_bytes(archive.read_bytes() + b"changed")
        with self.assertRaisesRegex(ValueError, "archive bytes disagree"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

        index, archive, record = self.make_capture()
        old = archive.read_bytes()
        with tarfile.open(archive, mode="w") as changed:
            archive_prefix = record["archives"][0]["name"][:-4]
            for name, payload in ((f"{archive_prefix}/mesa.txt", b"mesa fixture\n"),
                    (f"{archive_prefix}/ANV_SHADER_CAPTURE_0064.marker",
                        b"RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD")):
                info = tarfile.TarInfo(name)
                info.size = len(payload)
                changed.addfile(info, io.BytesIO(payload))
            original = record["shader_uploads"][0]
            info = tarfile.TarInfo(original["member"])
            payload = b"x" * original["byte_size"]
            info.size = len(payload)
            changed.addfile(info, io.BytesIO(payload))
            original_fs = record["shader_uploads"][1]
            info = tarfile.TarInfo(original_fs["member"])
            fs_payload = c_array("kN100R7ClearFragment")
            info.size = len(fs_payload)
            changed.addfile(info, io.BytesIO(fs_payload))
        archive_bytes = archive.read_bytes()
        record["archives"][0]["size"] = len(archive_bytes)
        record["archives"][0]["sha256"] = hashlib.sha256(archive_bytes).hexdigest()
        index.write_text(json.dumps(record), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "member content disagrees"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_member_id_and_stage_mismatch(self):
        index, _, record = self.make_capture()
        record["shader_uploads"][0]["shader_heap_gpu_va"] = "0x0000000300000188"
        index.write_text(json.dumps(record), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "disagrees with indexed member name"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_member_name_source_id_and_gpu_va_fields_are_not_swapped(self):
        index, _, record = self.make_capture()
        # The actual Mesa member is 0x<source-id>-<stage>-u<GPU-VA>-n<size>.
        # A GPU VA is also 16 hex digits, so this catches a swapped-field bug
        # even when both values satisfy their independent syntax checks.
        record["shader_uploads"][0]["source_hash"] = "0000000300000180"
        index.write_text(json.dumps(record), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "disagrees with indexed member name"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_gpu_address_wraparound(self):
        index, _, _ = self.make_capture([
            ("vs", "0xfffffffffffffff0", c_array("kN100R7PresentVertex"))])
        with self.assertRaisesRegex(ValueError, "overflows 64 bits"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

        index, _, record = self.make_capture()
        record["shader_uploads"][0]["stage"] = "fs"
        index.write_text(json.dumps(record), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "disagrees with indexed member name"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_trailing_bytes_after_shader_eot(self):
        valid = c_array("kN100R7PresentVertex")
        padded = valid + bytes(16)
        index, _, _ = self.make_capture([("vs", "0x0000000300000180", padded)])
        with self.assertRaisesRegex(ValueError, "analyzer rejected"):
            MODULE.analyze_index(index, self.capture, self.analyzer)

    def test_rejects_non_shader_upload_stages(self):
        index, _, _ = self.make_capture([
            ("cs", "0x0000000300000180", c_array("kN100R7PresentVertex"))])
        with self.assertRaisesRegex(ValueError, "unsupported captured shader stage"):
            MODULE.analyze_index(index, self.capture, self.analyzer)


if __name__ == "__main__":
    unittest.main()
