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
from pathlib import Path


TOOL = Path(__file__).with_name("join_rm006_owner_shader_log.py")
SPEC = importlib.util.spec_from_file_location("owner_shader_join", TOOL)
JOIN = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = JOIN
SPEC.loader.exec_module(JOIN)
FIXTURES = TOOL.parents[1] / "src/tests/add-ons/kernel/drivers/graphics"


def c_array(name):
    header = (FIXTURES / "intel_n100_rm001_r7_shader_fixture.h").read_text()
    match = re.search(rf"static const (?:unsigned char|uint8_t) {name}\[(\d*)\] = \{{(.*?)\}};",
                      header, re.S)
    if not match:
        raise AssertionError(f"missing fixture {name}")
    payload = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]{2})", match.group(2)))
    if match.group(1) and len(payload) != int(match.group(1)):
        raise AssertionError(f"fixture size mismatch for {name}")
    return payload


class OwnerShaderLogJoinTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="rm006-owner-shader-join-tests-")
        cls.root = Path(cls.temp.name)
        cls.capture = cls.root / "capture"
        cls.capture.mkdir()
        archive_name = "fixture.anv-shaders.mda.tar"
        prefix = archive_name[:-4]
        cls.base_va = 0x0000000300000100
        cls.first = c_array("kN100R7ClearFragment")
        cls.second = c_array("kN100R7PresentFragment")
        cls.offset = 128
        cls.payload = cls.first + bytes(cls.offset - len(cls.first)) + cls.second
        cls.member = f"{prefix}/0x0123456789abcdef-fs-u0000000300000100-n{len(cls.payload)}.bin"
        archive_path = cls.capture / archive_name
        with tarfile.open(archive_path, mode="w") as archive:
            for name, data in ((f"{prefix}/mesa.txt", b"mesa fixture\n"),
                    (f"{prefix}/ANV_SHADER_CAPTURE_0064.marker",
                        b"RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD"),
                    (cls.member, cls.payload)):
                info = tarfile.TarInfo(name)
                info.size = len(data)
                archive.addfile(info, io.BytesIO(data))
        archive_bytes = archive_path.read_bytes()
        cls.index = {
            "schema": "renkuos.anv_shader_capture.v1",
            "evidence_class": "indexed ANV post-relocation shader-heap upload input members",
            "candidate_id": "candidate-test", "run_id": "run-test",
            "workload": "RM006", "frame_label": "frame-30",
            "owner_runtime_sha256": "1" * 64, "anv_runtime_sha256": "2" * 64,
            "runtime_manifest_sha256": "3" * 64, "application_log_sha256": "4" * 64,
            "capture_indexer_sha256": "5" * 64,
            "capture_procedure_sha256": "6" * 64,
            "anv_capture_patch_sha256": "7" * 64,
            "anv_capture_marker_present": True, "mda_prefix": "fixture",
            "archives": [{"name": archive_name, "size": len(archive_bytes),
                "sha256": hashlib.sha256(archive_bytes).hexdigest()}],
            "shader_uploads": [{
                "archive": archive_name, "member": cls.member,
                "evidence_class": "anv_post_relocation_shader_heap_upload_input",
                "source_hash": "0123456789abcdef", "stage": "fs",
                "shader_heap_gpu_va": "0x0000000300000100",
                "declared_byte_size": len(cls.payload), "byte_size": len(cls.payload),
                "sha256": hashlib.sha256(cls.payload).hexdigest()}],
        }
        cls.index_path = cls.root / "capture-index.json"
        cls.index_path.write_text(json.dumps(cls.index), encoding="utf-8")
        cls.index, cls.report, cls.uploads = JOIN._load_capture(
            cls.index_path, cls.capture)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def log(self, *, sha=None, ksp=None, size=None, stage="FS", op=2, span=3,
            summary=True, prefix=""):
        digest = sha or hashlib.sha256(self.second).hexdigest()
        ksp = self.base_va + self.offset if ksp is None else ksp
        size = len(self.second) if size is None else size
        lines = [
            f"intel_memory_owner: rm006_shader_copy_v1 ticket=71 root_lease=81 op={op} "
            f"stage={stage} source_ksp={ksp:016x} bytes={size} "
            f"owner_image_gpu=0000000100000000 owner_shader_gpu=0000000100001000 "
            f"owner_span={span} owner_copy_sha256={digest}",
        ]
        if summary:
            lines.append("intel_memory_owner: rm006_shader_copy_v1 ticket=71 root_lease=81 "
                "status=complete record_count=1 owner_image_gpu=0000000100000000")
        return prefix + "\n".join(lines)

    def join(self, log=None, expected_candidate="candidate-test", expected_run="run-test"):
        return JOIN.join_owner_log(self.index, self.report, self.uploads,
            self.log() if log is None else log, expected_candidate, expected_run)

    def test_kernel_addresses_and_terminal_summary(self):
        log = self.log().replace("0000000100000000", "0000ffffffd40000")
        log = log.replace("0000000100001000", "0000ffffffd44000")
        lines = ["KERN: " + line for line in log.splitlines()]
        result = self.join("\n".join(lines))
        self.assertEqual(result["owner_image_gpu"], "0x0000ffffffd40000")
        with self.assertRaisesRegex(ValueError, "follow the final summary"):
            self.join("\n".join(reversed(lines)))

    def test_matches_second_kernel_at_verified_interior_offset(self):
        result = self.join()
        self.assertEqual(result["schema"], "renkuos.rm006_shader_copy_join.v1")
        self.assertFalse(result["physical_claim"])
        self.assertFalse(result["capture_completeness_verified"])
        match = result["matches"][0]
        self.assertEqual(match["anv_program_offset"], 128)
        self.assertEqual(match["operation_index"], 2)
        self.assertEqual(match["stage"], "fs")
        self.assertEqual(match["anv_program_index"], 1)
        self.assertEqual(match["owner_copy_sha256"], match["anv_program_sha256"])

    def test_rejects_owner_byte_hash_mismatch(self):
        with self.assertRaisesRegex(ValueError, "differ from the captured"):
            self.join(self.log(sha="0" * 64))

    def test_same_captured_kernel_can_map_to_distinct_operations(self):
        first = self.log(op=2, span=3).splitlines()[0]
        second = self.log(op=3, span=5).splitlines()[0]
        summary = ("intel_memory_owner: rm006_shader_copy_v1 ticket=71 root_lease=81 "
                   "status=complete record_count=2 owner_image_gpu=0000000100000000")
        result = self.join("\n".join((first, second, summary)))
        self.assertEqual([item["operation_index"] for item in result["matches"]], [2, 3])
        self.assertEqual([item["anv_program_index"] for item in result["matches"]], [1, 1])

    def test_rejects_non_boundary_or_interior_wrong_offset(self):
        with self.assertRaisesRegex(ValueError, "no exact complete ANV kernel boundary"):
            self.join(self.log(ksp=self.base_va + len(self.first),
                               size=len(self.second)))

    def test_rejects_size_stage_and_candidate_run_mismatch(self):
        with self.assertRaisesRegex(ValueError, "no exact complete ANV kernel boundary"):
            self.join(self.log(size=len(self.second) - 1))
        with self.assertRaisesRegex(ValueError, "no exact complete ANV kernel boundary"):
            self.join(self.log(stage="VS"))
        with self.assertRaisesRegex(ValueError, "candidate label disagrees"):
            self.join(expected_candidate="other-candidate")
        with self.assertRaisesRegex(ValueError, "run label disagrees"):
            self.join(expected_run="other-run")

    def test_rejects_incomplete_or_missing_summary(self):
        with self.assertRaisesRegex(ValueError, "complete RM006"):
            self.join(self.log(summary=False))
        with self.assertRaisesRegex(ValueError, "report incomplete"):
            self.join("intel_memory_owner: rm006_shader_copy_v1 ticket=71 "
                      "root_lease=81 status=incomplete")

    def test_owner_log_reader_rejects_symlink_and_oversized_input(self):
        with tempfile.TemporaryDirectory(prefix="rm006-owner-log-input-") as directory:
            root = Path(directory)
            target = root / "target.log"
            target.write_text("log", encoding="ascii")
            alias = root / "alias.log"
            alias.symlink_to(target)
            with self.assertRaisesRegex(ValueError, "non-symlink"):
                JOIN._read_owner_log(alias)
            large = root / "large.log"
            large.write_bytes(bytes(JOIN.MAX_OWNER_LOG_BYTES + 1))
            with self.assertRaisesRegex(ValueError, "1 MiB"):
                JOIN._read_owner_log(large)

    def test_rejects_wrong_log_image_identity_and_duplicate_operation_span(self):
        malformed = self.log().replace("owner_image_gpu=0000000100000000",
                                       "owner_image_gpu=0000000100000001", 1)
        with self.assertRaisesRegex(ValueError, "one ticket, lease, and immutable image"):
            self.join(malformed)
        duplicate = self.log().splitlines()[0] + "\n"
        duplicate += self.log(op=2, span=3).splitlines()[0] + "\n"
        duplicate += "intel_memory_owner: rm006_shader_copy_v1 ticket=71 root_lease=81 "
        duplicate += "status=complete record_count=2 owner_image_gpu=0000000100000000"
        with self.assertRaisesRegex(ValueError, "duplicates an operation/span"):
            self.join(duplicate)

    def test_rejects_duplicate_matching_upload_as_ambiguous(self):
        duplicate = dict(self.uploads[0])
        duplicate["upload_index"] = 1
        self.uploads.append(duplicate)
        try:
            with self.assertRaisesRegex(ValueError, "ambiguous ANV kernel boundary"):
                self.join()
        finally:
            self.uploads.pop()


if __name__ == "__main__":
    unittest.main()
