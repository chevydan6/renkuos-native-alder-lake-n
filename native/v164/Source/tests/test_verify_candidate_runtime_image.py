import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "tools/verify_candidate_runtime_image.py"
SPEC = importlib.util.spec_from_file_location("verify_candidate_runtime_image", SCRIPT)
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)


OWNER_PATH = VERIFY.OWNER_RUNTIME_PATH


class RuntimeImageVerifierTest(unittest.TestCase):
	def setUp(self):
		self.temp = tempfile.TemporaryDirectory()
		self.root = Path(self.temp.name)
		self.package_root = self.root / "package-runtime"
		self.direct_root = self.root / "direct-runtime"
		self.package_root.mkdir()
		self.direct_root.mkdir()
		self.manifest = self.root / "runtime.sha256"
		self.embedded = self.root / "embedded.sha256"
		self.entries = {}
		for index in range(247):
			if index == 0:
				name = OWNER_PATH
				path = self.package_root / name[len("system/"):]
			else:
				name = f"home/runtime-{index:03d}.bin"
				path = self.direct_root / name
			path.parent.mkdir(parents=True, exist_ok=True)
			data = f"fixture-{index}".encode()
			path.write_bytes(data)
			self.entries[name] = hashlib.sha256(data).hexdigest()
		self._write_manifest(self.manifest, self.entries)
		self.embedded.write_bytes(self.manifest.read_bytes())
		self.image = self.root / "image-with-unrelated-name.raw"
		self.image.write_bytes(b"pristine-image-fixture")
		self.readback = self.root / "copy-with-unrelated-name.bin"
		self.readback.write_bytes(self.image.read_bytes())
		self.image_sha = VERIFY.sha256(self.image)
		self.direct_owner = self.root / "built-owner.elf"
		self.direct_owner.write_bytes((self.package_root / OWNER_PATH[len("system/"):]).read_bytes())
		self.metadata = self.root / "package-manifest.json"
		self.metadata.write_text(json.dumps({
			"candidate_image_sha256": self.image_sha,
			"runtime_entry_count": 247,
			"audit": {"verified_runtime_entries": 247},
		}))

	def tearDown(self):
		self.temp.cleanup()

	@staticmethod
	def _write_manifest(path, entries):
		path.write_text("".join(f"{digest}  {name}\n"
			for name, digest in entries.items()))

	def _verify(self, entries=None, **kwargs):
		return VERIFY.verify_runtime(entries or self.entries,
			kwargs.get("package_root", self.package_root),
			kwargs.get("direct_root", self.direct_root))

	def test_full_manifest_embedded_copy_direct_owner_and_digest_discovery(self):
		entries = VERIFY.verify_embedded_manifest(self.manifest,
			self.embedded, 247)
		self.assertEqual(self._verify(entries), 247)
		self.assertEqual(VERIFY.verify_direct_inputs(entries,
			[f"{OWNER_PATH}={self.direct_owner}"])[OWNER_PATH]["sha256"],
			entries[OWNER_PATH])
		self.assertEqual(VERIFY.find_images_by_digest([self.root],
			self.image_sha, self.image.stat().st_size),
			sorted([str(self.image), str(self.readback)]))
		self.assertEqual(VERIFY.verify_readbacks([self.readback], self.image_sha,
			self.image.stat().st_size)[0]["sha256"], self.image_sha)

	def test_rejects_non_247_entry_manifest(self):
		with self.assertRaisesRegex(ValueError, "expected 248"):
			VERIFY.parse_manifest(self.manifest, 248)

	def test_rejects_duplicate_or_unsafe_manifest_path(self):
		duplicate = self.root / "duplicate.sha256"
		line = self.manifest.read_text().splitlines()[0]
		duplicate.write_text(line + "\n" + line + "\n")
		with self.assertRaisesRegex(ValueError, "duplicate"):
			VERIFY.parse_manifest(duplicate, 2)
		unsafe = self.root / "unsafe.sha256"
		unsafe.write_text(f"{'0' * 64}  ../outside\n")
		with self.assertRaisesRegex(ValueError, "unsafe"):
			VERIFY.parse_manifest(unsafe, 1)

	def test_rejects_noncanonical_path_alias_even_if_distinct_text(self):
		alias = self.root / "path-alias.sha256"
		alias.write_text("".join((
			f"{self.entries[OWNER_PATH]}  {OWNER_PATH}\n",
			f"{self.entries[OWNER_PATH]}  system/./add-ons/kernel/bus_managers/intel_memory_owner\n")))
		with self.assertRaisesRegex(ValueError, "unsafe runtime path"):
			VERIFY.parse_manifest(alias, 2)

	def test_rejects_reordered_embedded_manifest_even_if_rows_match(self):
		self.embedded.write_bytes(b"".join(reversed(self.manifest.read_bytes().splitlines(True))))
		with self.assertRaisesRegex(ValueError, "embedded image runtime manifest differs"):
			VERIFY.verify_embedded_manifest(self.manifest, self.embedded, 247)

	def test_rejects_embedded_manifest_disagreement(self):
		self.embedded.write_text(self.embedded.read_text().replace(
			self.entries[OWNER_PATH], "0" * 64, 1))
		with self.assertRaisesRegex(ValueError, "embedded image"):
			VERIFY.verify_embedded_manifest(self.manifest, self.embedded, 247)

	def test_rejects_missing_or_changed_extracted_runtime_entry(self):
		owner = self.package_root / OWNER_PATH[len("system/"):]
		owner.unlink()
		with self.assertRaises(FileNotFoundError):
			self._verify()
		owner.parent.mkdir(parents=True, exist_ok=True)
		owner.write_bytes(b"modified owner")
		with self.assertRaisesRegex(ValueError, "runtime SHA mismatch"):
			self._verify()

	def test_rejects_runtime_symlink_escaping_extraction_root(self):
		path = self.direct_root / "home/runtime-001.bin"
		path.unlink()
		path.symlink_to(self.root / "outside")
		(self.root / "outside").write_bytes(b"fixture-1")
		with self.assertRaisesRegex(ValueError, "escapes extraction root"):
			self._verify()

	def test_rejects_direct_input_and_candidate_metadata_mismatch(self):
		self.direct_owner.write_bytes(b"not owner")
		with self.assertRaisesRegex(ValueError, "direct input does not match"):
			VERIFY.verify_direct_inputs(self.entries,
				[f"{OWNER_PATH}={self.direct_owner}"])
		with self.assertRaisesRegex(ValueError, "image digest mismatch"):
			VERIFY.verify_metadata(self.metadata, "0" * 64, 247)

	def test_rejects_malformed_metadata_shapes(self):
		self.metadata.write_text("[]")
		with self.assertRaisesRegex(ValueError, "metadata must be a JSON object"):
			VERIFY.verify_metadata(self.metadata, self.image_sha, 247)
		self.metadata.write_text(json.dumps({
			"candidate_image_sha256": self.image_sha,
			"runtime_entry_count": 247,
			"audit": [],
		}))
		with self.assertRaisesRegex(ValueError, "audit must be a JSON object"):
			VERIFY.verify_metadata(self.metadata, self.image_sha, 247)

	def test_image_identity_requires_digest_even_when_name_matches(self):
		wrong = self.root / "renkuos-n100-suite-v94.img"
		wrong.write_bytes(b"wrong bytes, tempting name")
		with self.assertRaisesRegex(ValueError, "no image"):
			VERIFY.find_images_by_digest([self.root], self.image_sha,
				wrong.stat().st_size)

	def test_readback_must_match_size_and_digest(self):
		self.readback.write_bytes(b"modified" + b"!" * (self.image.stat().st_size - 8))
		with self.assertRaisesRegex(ValueError, "readback digest mismatch"):
			VERIFY.verify_readbacks([self.readback], self.image_sha,
				self.image.stat().st_size)


if __name__ == "__main__":
	unittest.main()
