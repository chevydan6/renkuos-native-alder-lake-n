import importlib.util
import io
import json
import tempfile
import tarfile
import unittest
from pathlib import Path
from types import SimpleNamespace


SCRIPT = Path(__file__).resolve().parents[1] / "tools/index_anv_shader_capture.py"
SPEC = importlib.util.spec_from_file_location("shader_capture", SCRIPT)
CAPTURE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CAPTURE)
MDA_PREFIX = "VNEXT-RM006-run-7"
MDA_ROOT = MDA_PREFIX + ".anv-shaders.mda"


class CaptureIndexerTest(unittest.TestCase):
    def test_index_limits_match_bounded_0070_upload_capture(self):
        patch = (CAPTURE.PATCH_SERIES_DIR /
                 "0070-anv-capture-blorp-internal-shader-uploads.patch").read_text()
        self.assertIn("const uint32_t max_capture_count = 64;", patch)
        self.assertIn("const uint32_t max_shader_bytes = 4 * 1024 * 1024;", patch)
        self.assertIn("const uint64_t max_total_bytes = 32 * 1024 * 1024;", patch)
        self.assertEqual(CAPTURE.MAX_SHADER_UPLOADS_PER_DEVICE, 64)
        self.assertEqual(CAPTURE.MAX_SHADER_BYTES, 4 * 1024 * 1024)
        self.assertEqual(CAPTURE.MAX_SHADER_UPLOAD_BYTES_PER_DEVICE,
                         32 * 1024 * 1024)

    def _build_note(self, root, anv_sha="b" * 64):
        patches, series_sha = CAPTURE.current_patch_series()
        markers = (
            "RENKUOS_ANV_PATCH_0032_BIND_RETRY",
            "RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD",
            "RENKUOS_ANV_PATCH_0065_MDA_WRITE_ERRORS",
            "RENKUOS_ANV_PATCH_0066_PRIVATE_RCS_GATE",
            "RENKUOS_ANV_PATCH_0067_EXPLICIT_MDA_DIR",
            "RENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE",
            "RENKUOS_ANV_PATCH_0069_PRIVATE_TRANSPORT",
            "RENKUOS_ANV_PATCH_0070_INTERNAL_FS_UPLOAD",
            "RENKUOS_ANV_PATCH_0071_PRESENT_TIMING",
            "RENKUOS_ANV_PATCH_0072_RETRACE_PUBLICATION",
        )
        note = {
            "schema": CAPTURE.BUILD_NOTE_SCHEMA,
            "anv_library_sha256": anv_sha,
            "patch_series": patches,
            "patch_series_sha256": series_sha,
            "required_binary_markers": [
                {"value": marker,
                 "sha256": CAPTURE.hashlib.sha256(marker.encode()).hexdigest()}
                for marker in markers
            ],
            "capture_runtime_default": (
                "disabled; ANV_DEBUG=shader-dump is required; "
                "RENKUOS_ANV_UPLOAD_CAPTURE_ONLY=1 suppresses assembly dumps"
            ),
            "package": {"sha256": "d" * 64, "anv_library_sha256": anv_sha},
            "package_stage_matches_validated_library": True,
        }
        path = root / "mesa-anv-build-note.json"
        path.write_text(json.dumps(note), encoding="utf-8")
        return path, note

    def _archive(self, root, members, mode="w", prefix=MDA_PREFIX, include_summary=True):
        path = root / f"{prefix}.anv-shaders.mda.tar"
        members = list(members)
        if include_summary and not any(
                isinstance(name, str) and name.endswith(CAPTURE.UPLOAD_SUMMARY_MEMBER)
                for name, _ in members):
            uploads = [(name, data) for name, data in members
                       if isinstance(name, str) and CAPTURE.UPLOAD_MEMBER.search(name)]
            summary = (
                CAPTURE.UPLOAD_SUMMARY_MARKER.decode() + "\n"
                f"attempted={len(uploads)}\n"
                f"captured={len(uploads)}\n"
                f"bytes={sum(len(data) for _, data in uploads)}\n"
                "skipped=0\nwrite_errors=0\ncomplete=1\n"
            ).encode("ascii")
            members.append((f"{CAPTURE.UPLOAD_SUMMARY_MEMBER}", summary))
        with tarfile.open(path, mode) as archive:
            for name, data in members:
                if isinstance(name, tarfile.TarInfo):
                    archive.addfile(name)
                    continue
                if name == "mesa.txt":
                    name = f"{MDA_ROOT}/mesa.txt"
                elif name.startswith("anv-shaders/"):
                    name = f"{MDA_ROOT}/{name[len('anv-shaders/'):]}"
                elif not name.startswith(MDA_ROOT + "/"):
                    name = f"{MDA_ROOT}/{name}"
                info = tarfile.TarInfo(name)
                info.size = len(data)
                archive.addfile(info, io.BytesIO(data))
        return path

    def test_indexes_exact_post_relocation_upload_members(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            vs = bytes(range(16))
            fs = bytes(range(32))
            self._archive(root, [
                ("mesa.txt", b"Mesa diagnostic archive test metadata\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n16.bin", vs),
                ("anv-shaders/0xe1e0fb29de55e9d9-fs-u0000000300000400-n32.bin", fs),
                ("vs_main/assembly", b"diagnostic text"),
            ])
            archives, uploads = CAPTURE.collect(root, MDA_PREFIX)
            self.assertEqual(len(archives), 1)
            self.assertEqual([(item["stage"], item["byte_size"]) for item in uploads],
                             [("vs", 16), ("fs", 32)])
            self.assertEqual(uploads[0]["sha256"], CAPTURE.hashlib.sha256(vs).hexdigest())
            self.assertEqual(uploads[0]["shader_heap_gpu_va"], "0x0000000300000180")
            self.assertEqual(uploads[0]["source_hash"], "a2bb56db7efb8737")
            self.assertRegex(uploads[0]["source_hash"], r"^[0-9a-f]{16}$")
            self.assertEqual(uploads[0]["declared_byte_size"], 16)
            self.assertEqual(uploads[0]["evidence_class"],
                             "anv_post_relocation_shader_heap_upload_input")

    def test_indexes_observed_39_uploads_within_0070_cap(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            members = [
                ("mesa.txt", b"Mesa diagnostic archive test metadata\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
            ]
            for index in range(39):
                members.append((
                    f"anv-shaders/0x{index + 1:016x}-fs-u{0x300000180 + index * 16:016x}-n1.bin",
                    b"x"))
            self._archive(root, members)
            archives, uploads = CAPTURE.collect(root, MDA_PREFIX)
            self.assertEqual(len(archives), 1)
            self.assertEqual(len(uploads), 39)

    def test_fails_when_archive_has_no_raw_upload_binary(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [("mesa.txt", b"Mesa test\n"), ("vs_main/assembly", b"text only")])
            with self.assertRaisesRegex(ValueError, "no raw 0064-marked"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_unmarked_upload_member(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            with self.assertRaisesRegex(ValueError, "lacks the 0064 patch marker"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_wrong_capture_marker_contents(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", b"not the patch marker"),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            with self.assertRaisesRegex(ValueError, "0064 marker"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_missing_0068_upload_summary(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._archive(root, [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")],
                include_summary=False)
            with self.assertRaisesRegex(ValueError, "lacks the 0068 completion summary"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_incomplete_0068_upload_summary(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            summary = (
                CAPTURE.UPLOAD_SUMMARY_MARKER.decode() + "\n"
                "attempted=2\ncaptured=1\nbytes=2\nskipped=1\n"
                "write_errors=0\ncomplete=0\n").encode("ascii")
            self._archive(root, [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0068.summary", summary)])
            with self.assertRaisesRegex(ValueError, "skipped/incomplete shader uploads"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_oversized_binary_member_before_reading(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            original_limit = CAPTURE.MAX_SHADER_BYTES
            try:
                CAPTURE.MAX_SHADER_BYTES = 1
                with self.assertRaisesRegex(ValueError, "invalid shader binary size"):
                    CAPTURE.collect(directory, MDA_PREFIX)
            finally:
                CAPTURE.MAX_SHADER_BYTES = original_limit

    def test_rejects_partial_upload_member_length(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n99.bin",
                 b"short")])
            with self.assertRaisesRegex(ValueError, "size disagrees with filename"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_incomplete_archive(self):
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory) / f"{MDA_PREFIX}.anv-shaders.mda.tar").write_bytes(b"incomplete archive")
            with self.assertRaisesRegex(ValueError, "truncated or unaligned tar extent"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_corrupt_tar_end_blocks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive_path = self._archive(root, [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            data = archive_path.read_bytes()
            archive_path.write_bytes(data[:-1024] + b"x" * 1024)
            with self.assertRaisesRegex(ValueError, "zero tar end blocks"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_archive_missing_mda_root_metadata(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            with self.assertRaisesRegex(ValueError, "lacks expected internal mesa.txt"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_archive_with_wrong_operator_prefix(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")],
                prefix=MDA_PREFIX + "0")
            with self.assertRaisesRegex(ValueError, "does not exactly match expected prefix/name"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_unexpected_internal_archive_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                (f"{MDA_ROOT}-wrong/mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            with self.assertRaisesRegex(ValueError, "lacks expected internal mesa.txt"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_nested_shader_upload_member(self):
        with tempfile.TemporaryDirectory() as directory:
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/nested/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            with self.assertRaisesRegex(ValueError, "direct child"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_mda_prefix_values_that_change_mesa_archive_internal_name(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, "cannot be 'timestamp'"):
                CAPTURE.collect(directory, "timestamp")
            with self.assertRaisesRegex(ValueError, "cannot be 'timestamp'"):
                CAPTURE.collect(directory, "candidate.tar-run")

    def test_rejects_oversized_symlink_header_before_skipping(self):
        with tempfile.TemporaryDirectory() as directory:
            link = tarfile.TarInfo(f"{MDA_ROOT}/diagnostic/link")
            link.type = tarfile.SYMTYPE
            link.linkname = "target"
            link.size = CAPTURE.MAX_UNCOMPRESSED_MEMBER_BYTES + 1
            self._archive(Path(directory), [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                (link, None),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n2.bin", b"12")])
            with self.assertRaisesRegex(ValueError, "expanded-member limit"):
                CAPTURE.collect(directory, MDA_PREFIX)

    def test_rejects_shader_member_one_over_4mib_cap(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = b"x" * (CAPTURE.MAX_SHADER_BYTES + 1)
            self._archive(root, [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                (f"anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n{len(payload)}.bin", payload)])
            with self.assertRaisesRegex(ValueError, "invalid shader binary size"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_upload_count_one_over_0070_cap(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            members = [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
            ]
            for index in range(CAPTURE.MAX_SHADER_UPLOADS_PER_DEVICE + 1):
                members.append((
                    f"anv-shaders/0x{index:016x}-vs-u{0x300000180 + index * 16:016x}-n1.bin",
                    b"x"))
            self._archive(root, members)
            with self.assertRaisesRegex(ValueError, "upload count exceeds"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_upload_bytes_one_over_0064_cap(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload_size = 1024 * 1024
            members = [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
            ]
            for index in range(CAPTURE.MAX_SHADER_UPLOADS_PER_DEVICE):
                size = payload_size + (1 if index == 0 else 0)
                members.append((
                    f"anv-shaders/0x{index:016x}-vs-u{0x300000180 + index * 0x1000:016x}-n{size}.bin",
                    b"x" * size))
            self._archive(root, members)
            with self.assertRaisesRegex(ValueError, "upload bytes exceed"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_member_expansion_over_limit_even_for_non_shader_member(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            original_limit = CAPTURE.MAX_UNCOMPRESSED_MEMBER_BYTES
            try:
                CAPTURE.MAX_UNCOMPRESSED_MEMBER_BYTES = 8
                self._archive(root, [
                    ("mesa.txt", b"Mesa test\n"),
                    ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                    ("diagnostic/large.txt", b"x" * 9),
                    ("anv-shaders/0x0000000000000001-vs-u0000000300000180-n2.bin", b"12"),
                ])
                with self.assertRaisesRegex(ValueError, "expanded-member limit"):
                    CAPTURE.collect(root, MDA_PREFIX)
            finally:
                CAPTURE.MAX_UNCOMPRESSED_MEMBER_BYTES = original_limit

    def test_rejects_total_expanded_member_data_over_limit(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            original_limit = CAPTURE.MAX_UNCOMPRESSED_TOTAL_BYTES
            try:
                CAPTURE.MAX_UNCOMPRESSED_TOTAL_BYTES = 64
                self._archive(root, [
                    ("mesa.txt", b"Mesa test\n"),
                    ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                    ("diagnostic/one.txt", b"x" * 20),
                    ("diagnostic/two.txt", b"y" * 20),
                    ("anv-shaders/0x0000000000000001-vs-u0000000300000180-n2.bin", b"12"),
                ])
                with self.assertRaisesRegex(ValueError, "expanded member data exceeds"):
                    CAPTURE.collect(root, MDA_PREFIX)
            finally:
                CAPTURE.MAX_UNCOMPRESSED_TOTAL_BYTES = original_limit

    def test_rejects_compressed_mda_archive_before_expansion(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._archive(root, [
                ("mesa.txt", b"Mesa test\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("diagnostic/compressible.txt", b"x" * (1024 * 1024)),
            ], mode="w:gz")
            with self.assertRaisesRegex(ValueError, "compressed MDA archives"):
                CAPTURE.collect(root, MDA_PREFIX)

    def test_rejects_malformed_runtime_manifest(self):
        with tempfile.TemporaryDirectory() as directory:
            manifest = Path(directory) / "runtime.sha256"
            manifest.write_text("owner runtime is candidate VNext\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "not a sha256sum entry"):
                CAPTURE.read_runtime_manifest(manifest)

    def test_rejects_preserved_runtime_artifact_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runtime_file = root / "system/lib/libvulkan_intel.so"
            runtime_file.parent.mkdir(parents=True)
            runtime_file.write_bytes(b"different DSO")
            manifest = root / "runtime.sha256"
            manifest.write_text(f"{'a' * 64}  system/lib/libvulkan_intel.so\n",
                                encoding="utf-8")
            entries = CAPTURE.read_runtime_manifest(manifest)
            with self.assertRaisesRegex(ValueError, "artifact bytes disagree"):
                CAPTURE.verify_manifest_entry(entries, manifest,
                    "system/lib/libvulkan_intel.so", "a" * 64, "ANV")

    def test_run_labels_are_restricted(self):
        with self.assertRaisesRegex(ValueError, "invalid run_id"):
            CAPTURE.checked_label("run_id", "../outside")

    @unittest.skipUnless(CAPTURE.CAPTURE_PROCEDURE.is_file(),
                         "docs/rm006-shader-identity-capture.md is not published")
    def test_record_binds_candidate_manifest_and_log_hashes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._archive(root, [
                ("mesa.txt", b"Mesa diagnostic archive test metadata\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n13.bin",
                 b"captured code")])
            manifest = root / "runtime.sha256"
            log = root / "run.log"
            build_note, _ = self._build_note(root)
            manifest.write_text(f"{'a' * 64}  system/owner.so\n{'b' * 64}  system/libvulkan_intel.so\n",
                                encoding="utf-8")
            log.write_text("RM006 start run-7\nRENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE\n",
                           encoding="utf-8")
            args = SimpleNamespace(
                candidate_id="VNext", run_id="run-7", workload="RM006",
                frame_label="frame-0", mda_prefix="VNEXT-RM006-run-7", owner_sha256="a" * 64,
                anv_sha256="b" * 64, owner_manifest_entry="system/owner.so", anv_manifest_entry="system/libvulkan_intel.so",
                runtime_manifest=str(manifest),
                anv_build_note=str(build_note),
                application_log=str(log), capture_dir=str(root),
            )
            record = CAPTURE.build_record(args)
            self.assertEqual(record["schema"], "renkuos.anv_shader_capture.v1")
            self.assertTrue(record["upload_capture_summary_present"])
            self.assertTrue(record["upload_capture_complete"])
            self.assertEqual(record["shader_uploads"][0]["sha256"],
                             CAPTURE.hashlib.sha256(b"captured code").hexdigest())
            self.assertEqual(record["application_log_sha256"], CAPTURE.file_sha256(log))
            self.assertEqual(record["capture_indexer_sha256"],
                             CAPTURE.file_sha256(SCRIPT))
            self.assertEqual(record["anv_capture_patch_sha256"],
                             CAPTURE.file_sha256(CAPTURE.CAPTURE_PATCH))
            self.assertEqual(record["anv_tar_error_patch_sha256"],
                             CAPTURE.file_sha256(CAPTURE.TAR_ERROR_PATCH))
            self.assertEqual(record["anv_build_note_sha256"],
                             CAPTURE.file_sha256(build_note))
            self.assertEqual(record["anv_package_sha256"], "d" * 64)
            self.assertEqual(record["capture_procedure_sha256"],
                             CAPTURE.file_sha256(CAPTURE.CAPTURE_PROCEDURE))
            json.dumps(record)

    def test_record_rejects_runtime_hashes_absent_from_manifest(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._archive(root, [
                ("mesa.txt", b"Mesa diagnostic archive test metadata\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n13.bin",
                 b"captured code")])
            manifest = root / "runtime.sha256"
            log = root / "run.log"
            build_note, _ = self._build_note(root)
            manifest.write_text(f"{'c' * 64}  system/other.so\n", encoding="utf-8")
            log.write_text("RM006 start run-7\nRENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE\n",
                           encoding="utf-8")
            args = SimpleNamespace(
                candidate_id="VNext", run_id="run-7", workload="RM006",
                frame_label="frame-0", mda_prefix="VNEXT-RM006-run-7", owner_sha256="a" * 64,
                anv_sha256="b" * 64, owner_manifest_entry="system/owner.so", anv_manifest_entry="system/libvulkan_intel.so",
                runtime_manifest=str(manifest),
                anv_build_note=str(build_note),
                application_log=str(log), capture_dir=str(root),
            )
            with self.assertRaisesRegex(ValueError, "exact runtime manifest entry"):
                CAPTURE.build_record(args)

    def test_build_note_rejects_missing_or_mutated_patch_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["patch_series"] = [entry for entry in note["patch_series"]
                                    if entry["name"] != CAPTURE.TAR_ERROR_PATCH.name]
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "patch payload hashes differ"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_mutated_staged_dso_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["package_stage_matches_validated_library"] = False
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "verified package staging"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_package_dso_hash_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["package"]["anv_library_sha256"] = "e" * 64
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "package DSO identity"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_excessive_json_nesting(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "deep.json"
            path.write_text('{"a":' * 2000 + "0" + "}" * 2000, encoding="utf-8")
            # The decoder may accept or reject this depth depending on the
            # Python build. Either way it must fail as a controlled input
            # error rather than leaking RecursionError from validation.
            with self.assertRaises(ValueError):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_missing_0064_patch_marker(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["required_binary_markers"] = [entry for entry in
                note["required_binary_markers"]
                if entry["value"] != "RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD"]
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "marker payload hashes"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_missing_0065_patch_marker(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["required_binary_markers"] = [entry for entry in
                note["required_binary_markers"]
                if entry["value"] != "RENKUOS_ANV_PATCH_0065_MDA_WRITE_ERRORS"]
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "marker payload hashes"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_missing_0066_patch_marker(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["required_binary_markers"] = [entry for entry in
                note["required_binary_markers"]
                if entry["value"] != "RENKUOS_ANV_PATCH_0066_PRIVATE_RCS_GATE"]
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "marker payload hashes"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_missing_0068_patch_marker(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, note = self._build_note(root)
            note["required_binary_markers"] = [entry for entry in
                note["required_binary_markers"]
                if entry["value"] != "RENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE"]
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "marker payload hashes"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_build_note_rejects_missing_retrace_publication_marker(self):
        with tempfile.TemporaryDirectory() as directory:
            path, note = self._build_note(Path(directory))
            marker = note["required_binary_markers"].pop()
            self.assertEqual(marker["value"], "RENKUOS_ANV_PATCH_0072_RETRACE_PUBLICATION")
            path.write_text(json.dumps(note), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "marker payload hashes"):
                CAPTURE.verify_anv_build_note(path, "b" * 64)

    def test_record_requires_runtime_upload_only_mode_marker(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._archive(root, [
                ("mesa.txt", b"Mesa diagnostic archive test metadata\n"),
                ("anv-shaders/ANV_SHADER_CAPTURE_0064.marker", CAPTURE.PATCH_MARKER),
                ("anv-shaders/0xa2bb56db7efb8737-vs-u0000000300000180-n13.bin",
                 b"captured code")])
            manifest = root / "runtime.sha256"
            log = root / "run.log"
            build_note, _ = self._build_note(root)
            manifest.write_text(f"{'a' * 64}  system/owner.so\n{'b' * 64}  system/libvulkan_intel.so\n",
                                encoding="utf-8")
            log.write_text("RM006 start run-7\n", encoding="utf-8")
            args = SimpleNamespace(
                candidate_id="VNext", run_id="run-7", workload="RM006",
                frame_label="frame-0", mda_prefix="VNEXT-RM006-run-7", owner_sha256="a" * 64,
                anv_sha256="b" * 64, owner_manifest_entry="system/owner.so", anv_manifest_entry="system/libvulkan_intel.so",
                runtime_manifest=str(manifest), anv_build_note=str(build_note),
                application_log=str(log), capture_dir=str(root))
            with self.assertRaisesRegex(ValueError, "does not prove 0068 upload-only"):
                CAPTURE.build_record(args)


if __name__ == "__main__":
    unittest.main()
