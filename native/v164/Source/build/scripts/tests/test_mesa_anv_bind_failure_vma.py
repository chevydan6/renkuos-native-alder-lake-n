#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[3]
PATCH = ROOT / "3rdparty/mesa/patches/mesa-26.3.0/0032-anv-renkuos-preserve-vma-on-bind-failure.patch"


class MesaAnvBindFailureVmaTest(unittest.TestCase):
    def test_unified_hunk_counts_match_patch_lines(self):
        patch = PATCH.read_text(encoding="utf-8").splitlines()
        hunk_header = re.compile(
            r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@"
        )
        for index, line in enumerate(patch):
            match = hunk_header.match(line)
            if match is None:
                continue

            old_expected = int(match.group(2) or "1")
            new_expected = int(match.group(4) or "1")
            old_actual = 0
            new_actual = 0
            for hunk_line in patch[index + 1:]:
                if hunk_line.startswith(("@@ ", "diff --git ")):
                    break
                if hunk_line.startswith("\\"):
                    continue
                if hunk_line.startswith("+"):
                    new_actual += 1
                elif hunk_line.startswith("-"):
                    old_actual += 1
                elif hunk_line.startswith(" "):
                    old_actual += 1
                    new_actual += 1

            self.assertEqual(
                (old_actual, new_actual),
                (old_expected, new_expected),
                f"wrong line counts in unified diff hunk {line}",
            )

    def test_vma_release_follows_proven_unbind_and_close_retry(self):
        patch = PATCH.read_text(encoding="utf-8")
        allocator = patch.split(
            "diff --git a/src/intel/vulkan/anv_allocator.c", 1
        )[1].split(
            "diff --git a/src/intel/vulkan/tests/anv_renkuos_backend_test.c", 1
        )[0]
        self.assertIn("vm_unbind_bo(device, bo) == VK_SUCCESS", allocator)
        self.assertIn("anv_bo_vma_free(device, bo)", allocator)
        self.assertIn("RENKUOS_ANV_PATCH_0032_BIND_RETRY", allocator)
        cleanup = allocator.index(
            "+         anv_renkuos_cleanup_failed_bind(device, &new_bo)"
        )
        fallback_free = allocator.index(
            "+         anv_bo_vma_free(device, &new_bo)"
        )
        self.assertLess(cleanup, fallback_free,
                        "RenkuOS cleanup must keep failure handling before fallback free")
        self.assertIn("-      anv_bo_vma_free(device, &new_bo);", allocator)

        regression = patch.split(
            "diff --git a/src/intel/vulkan/tests/anv_renkuos_backend_test.c", 1
        )[1]
        self.assertIn("s_test_vm_unbind_result = VK_ERROR_DEVICE_LOST", regression)
        self.assertIn("B_BUSY", regression)
        self.assertIn("B_OK", regression)
        self.assertIn("permanent_failure_bo", regression)


if __name__ == "__main__":
    unittest.main()
