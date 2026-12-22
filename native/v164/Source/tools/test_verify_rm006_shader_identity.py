"""Focused host tests for the RM006 shader evidence join contract."""

import copy
import hashlib
import importlib.util
import unittest
from pathlib import Path


SCRIPT = Path(__file__).with_name("verify_rm006_shader_identity.py")
SPEC = importlib.util.spec_from_file_location("shader_identity", SCRIPT)
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)

PAYLOAD = bytes(range(32))
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()
IDENTITY = {
    "candidate_id": "VNext",
    "run_id": "rm006-frame0-001",
    "workload": "RM006",
    "frame_label": "frame-0",
    "owner_runtime_sha256": "a" * 64,
    "anv_runtime_sha256": "b" * 64,
    "runtime_manifest_sha256": "c" * 64,
    "application_log_sha256": "d" * 64,
}


def records():
    anv = {
        "schema": VERIFY.ANV_SCHEMA,
        "evidence_class": "candidate-run ANV post-relocation shader-heap upload inputs",
        **IDENTITY,
        "archives": [{"name": "rm006.mda.tar", "size": 100, "sha256": "e" * 64}],
        "shader_uploads": [{
            "evidence_class": VERIFY.ANV_EVIDENCE,
            "source_hash": "0123456789abcdef",
            "stage": "vs",
            "shader_heap_gpu_va": "0x0000000300000180",
            "declared_byte_size": len(PAYLOAD),
            "byte_size": len(PAYLOAD),
            "sha256": DIGEST,
            "archive": "rm006.mda.tar",
            "member": "anv/vertex-upload.bin",
        }],
    }
    owner = {
        "schema": VERIFY.OWNER_SCHEMA,
        "evidence_class": "candidate-run owner-copied shader image spans",
        **IDENTITY,
        "shader_copies": [{
            "evidence_class": VERIFY.OWNER_EVIDENCE,
            "shader_stage": "vertex",
            "shader_gpu_va": "0x0000000300000180",
            "shader_byte_size": len(PAYLOAD),
            "owner_copy_sha256": DIGEST,
            "operation_index": 3,
            "owner_span_index": 8,
            "owner_image_sha256": "f" * 64,
        }],
    }
    return anv, owner


class ShaderIdentityJoinTest(unittest.TestCase):
    def test_positive_join_preserves_context_and_every_upload(self):
        anv, owner = records()
        result = VERIFY.join_records(anv, owner)
        self.assertEqual(result["schema"], VERIFY.JOIN_SCHEMA)
        self.assertEqual(len(result["anv_uploads"]), 1)
        self.assertEqual(result["matches"][0]["stage"], "vs")
        self.assertEqual(result["matches"][0]["workload"], "RM006")
        self.assertEqual(result["matches"][0]["frame_label"], "frame-0")
        self.assertEqual(result["matches"][0]["anv_upload_index"], 0)

    def test_rejects_owner_copy_byte_mismatch(self):
        anv, owner = records()
        owner["shader_copies"][0]["owner_copy_sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "bytes do not match"):
            VERIFY.join_records(anv, owner)

    def test_rejects_gpu_va_mismatch(self):
        anv, owner = records()
        owner["shader_copies"][0]["shader_gpu_va"] = "0x0000000300000190"
        with self.assertRaisesRegex(ValueError, "no exact ANV"):
            VERIFY.join_records(anv, owner)

    def test_rejects_size_mismatch(self):
        anv, owner = records()
        owner["shader_copies"][0]["shader_byte_size"] += 1
        with self.assertRaisesRegex(ValueError, "no exact ANV"):
            VERIFY.join_records(anv, owner)

    def test_rejects_stage_mismatch(self):
        anv, owner = records()
        owner["shader_copies"][0]["shader_stage"] = "fragment"
        with self.assertRaisesRegex(ValueError, "no exact ANV"):
            VERIFY.join_records(anv, owner)

    def test_rejects_candidate_or_run_mismatch(self):
        for field, value in (("candidate_id", "VOther"), ("run_id", "other-run")):
            with self.subTest(field=field):
                anv, owner = records()
                owner[field] = value
                with self.assertRaisesRegex(ValueError, "identity mismatch"):
                    VERIFY.join_records(anv, owner)

    def test_reports_repeated_variant_as_ambiguous_even_if_hash_repeats(self):
        anv, owner = records()
        duplicate = copy.deepcopy(anv["shader_uploads"][0])
        duplicate["source_hash"] = "fedcba9876543210"
        duplicate["member"] = "anv/another-variant.bin"
        anv["shader_uploads"].append(duplicate)
        with self.assertRaisesRegex(ValueError, "ambiguous ANV"):
            VERIFY.join_records(anv, owner)

    def test_rejects_workload_or_frame_context_mismatch(self):
        for field, value in (("workload", "RM001"), ("frame_label", "frame-30")):
            with self.subTest(field=field):
                anv, owner = records()
                owner[field] = value
                with self.assertRaisesRegex(ValueError, "identity mismatch"):
                    VERIFY.join_records(anv, owner)

    def test_rejects_each_runtime_identity_mismatch(self):
        for field in ("owner_runtime_sha256", "anv_runtime_sha256",
                      "runtime_manifest_sha256", "application_log_sha256"):
            with self.subTest(field=field):
                anv, owner = records()
                owner[field] = "9" * 64
                with self.assertRaisesRegex(ValueError, "identity mismatch"):
                    VERIFY.join_records(anv, owner)

    def test_rejects_duplicate_operation_span_pair(self):
        anv, owner = records()
        duplicate = copy.deepcopy(owner["shader_copies"][0])
        duplicate["shader_gpu_va"] = "0x0000000300000200"
        duplicate["owner_span_index"] += 1
        owner["shader_copies"].append(duplicate)
        # A duplicate pair is rejected before matching the differing range.
        owner["shader_copies"][1]["owner_span_index"] = owner["shader_copies"][0]["owner_span_index"]
        with self.assertRaisesRegex(ValueError, "duplicates an operation_index/owner_span_index"):
            VERIFY.join_records(anv, owner)

    def test_requires_one_pinned_owner_image_for_all_copies(self):
        anv, owner = records()
        del owner["shader_copies"][0]["owner_image_sha256"]
        with self.assertRaisesRegex(ValueError, "owner_image_sha256"):
            VERIFY.join_records(anv, owner)

        anv, owner = records()
        duplicate = copy.deepcopy(owner["shader_copies"][0])
        duplicate["owner_span_index"] += 1
        duplicate["shader_gpu_va"] = "0x0000000300000200"
        duplicate["owner_image_sha256"] = "9" * 64
        owner["shader_copies"].append(duplicate)
        with self.assertRaisesRegex(ValueError, "one immutable owner image"):
            VERIFY.join_records(anv, owner)


if __name__ == "__main__":
    unittest.main()
