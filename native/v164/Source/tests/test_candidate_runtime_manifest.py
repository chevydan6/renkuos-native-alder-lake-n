import hashlib
import importlib.util
import json
import tempfile
import unittest
from unittest import mock
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / "tools/create_candidate_runtime_manifest.py"
SPEC = importlib.util.spec_from_file_location("candidate_runtime_manifest", SCRIPT)
MANIFEST = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MANIFEST)


class CandidateRuntimeManifestTest(unittest.TestCase):
    def _root(self, directory):
        root = Path(directory) / "candidate-root"
        owner = root / MANIFEST.OWNER_PATH
        anv = root / MANIFEST.ANV_PATH
        owner.parent.mkdir(parents=True)
        anv.parent.mkdir(parents=True)
        owner.write_bytes(b"built owner module bytes\0")
        anv.write_bytes(b"staged ANV DSO bytes\0")
        return root, owner, anv

    def _create(self, root, output, **kwargs):
        return MANIFEST.create_manifest(
            root, output / "runtime-manifest.sha256", output / "identity.json",
            "V77-CANDIDATE", "source-deadbeef", "build-42", **kwargs)

    def test_emits_sha256sum_paths_and_deterministic_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            root, owner, anv = self._root(directory)
            output = Path(directory) / "evidence"
            output.mkdir()
            self._create(root, output)
            manifest_path = output / "runtime-manifest.sha256"
            expected = (
                f"{hashlib.sha256(owner.read_bytes()).hexdigest()}  {MANIFEST.OWNER_PATH}\n"
                f"{hashlib.sha256(anv.read_bytes()).hexdigest()}  {MANIFEST.ANV_PATH}\n")
            self.assertEqual(manifest_path.read_text(encoding="ascii"), expected)
            record = json.loads((output / "identity.json").read_text(encoding="utf-8"))
            self.assertEqual(record["candidate_id"], "V77-CANDIDATE")
            self.assertEqual(record["source_revision"], "source-deadbeef")
            self.assertEqual(record["build_id"], "build-42")
            self.assertEqual(record["runtime_manifest_sha256"],
                             hashlib.sha256(expected.encode("ascii")).hexdigest())
            first_manifest = manifest_path.read_bytes()
            first_record = (output / "identity.json").read_bytes()
            self._create(root, output)
            self.assertEqual(manifest_path.read_bytes(), first_manifest)
            self.assertEqual((output / "identity.json").read_bytes(), first_record)

    def test_optional_extracted_package_readbacks_must_match(self):
        with tempfile.TemporaryDirectory() as directory:
            root, owner, anv = self._root(directory)
            readback_owner = Path(directory) / "package-extract/owner"
            readback_anv = Path(directory) / "package-extract/anv"
            readback_owner.parent.mkdir()
            readback_owner.write_bytes(owner.read_bytes())
            readback_anv.write_bytes(anv.read_bytes())
            output = Path(directory) / "evidence"
            output.mkdir()
            record = self._create(root, output, verify_owner_file=readback_owner,
                                  verify_anv_file=readback_anv)
            self.assertTrue(record["package_readbacks"]["owner_module"]["matches"])
            self.assertTrue(record["package_readbacks"]["anv_library"]["matches"])

    def test_rejects_missing_runtime_file(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _, _ = self._root(directory)
            (root / MANIFEST.ANV_PATH).unlink()
            output = Path(directory) / "evidence"
            output.mkdir()
            with self.assertRaisesRegex(ValueError, "regular non-symlink"):
                self._create(root, output)

    def test_rejects_symlinked_runtime_file(self):
        with tempfile.TemporaryDirectory() as directory:
            root, owner, _ = self._root(directory)
            target = Path(directory) / "other-owner"
            target.write_bytes(owner.read_bytes())
            owner.unlink()
            owner.symlink_to(target)
            output = Path(directory) / "evidence"
            output.mkdir()
            with self.assertRaisesRegex(ValueError, "regular non-symlink"):
                self._create(root, output)

    def test_rejects_swapped_package_readbacks(self):
        with tempfile.TemporaryDirectory() as directory:
            root, owner, anv = self._root(directory)
            output = Path(directory) / "evidence"
            output.mkdir()
            with self.assertRaisesRegex(ValueError, "owner package readback hash mismatch"):
                self._create(root, output, verify_owner_file=anv,
                             verify_anv_file=owner)

    def test_rejects_modified_package_readback(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _, anv = self._root(directory)
            modified = Path(directory) / "modified-anv.so"
            modified.write_bytes(anv.read_bytes() + b"changed")
            output = Path(directory) / "evidence"
            output.mkdir()
            with self.assertRaisesRegex(ValueError, "ANV package readback hash mismatch"):
                self._create(root, output, verify_anv_file=modified)

    def test_rejects_package_readback_through_symlinked_parent(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _, anv = self._root(directory)
            real_directory = Path(directory) / "package-real"
            real_directory.mkdir()
            readback = real_directory / "libvulkan_intel.so"
            readback.write_bytes(anv.read_bytes())
            linked_directory = Path(directory) / "package-link"
            linked_directory.symlink_to(real_directory, target_is_directory=True)
            output = Path(directory) / "evidence"
            output.mkdir()
            with self.assertRaisesRegex(ValueError, "ANV package readback.*non-symlink"):
                self._create(root, output, verify_anv_file=linked_directory / readback.name)

    def test_second_output_failure_rolls_back_manifest_and_record_pair(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _, _ = self._root(directory)
            output = Path(directory) / "evidence"
            output.mkdir()
            manifest = output / "runtime-manifest.sha256"
            record = output / "identity.json"
            manifest.write_bytes(b"old manifest\n")
            record.write_bytes(b"old record\n")
            real_replace = MANIFEST.os.replace
            failed = False

            def fail_record_replace(source, destination):
                nonlocal failed
                if Path(destination) == record and not failed:
                    failed = True
                    raise OSError("injected identity record replace failure")
                return real_replace(source, destination)

            with mock.patch.object(MANIFEST.os, "replace", side_effect=fail_record_replace):
                with self.assertRaisesRegex(OSError, "injected identity record"):
                    MANIFEST.create_manifest(root, manifest, record,
                        "V77-CANDIDATE", "source-deadbeef", "build-42")
            self.assertEqual(manifest.read_bytes(), b"old manifest\n")
            self.assertEqual(record.read_bytes(), b"old record\n")

    def test_rejects_output_inside_candidate_root(self):
        with tempfile.TemporaryDirectory() as directory:
            root, _, _ = self._root(directory)
            with self.assertRaisesRegex(ValueError, "outside the candidate root"):
                MANIFEST.create_manifest(root, root / "manifest.sha256",
                    Path(directory) / "identity.json", "V77", "source", "build")


if __name__ == "__main__":
    unittest.main()
