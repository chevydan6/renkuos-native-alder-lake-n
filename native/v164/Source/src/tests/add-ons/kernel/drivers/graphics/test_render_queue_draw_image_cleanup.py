#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"


class RenderQueueDrawImageCleanupTest(unittest.TestCase):
    def test_setup_bind_rollback_success_releases_local_image_storage(self):
        source = SOURCE.read_text()
        start = source.index("RenderQueueBindSetupImageForLease(")
        end = source.index("static bool\nRenderQueueReleaseArenaLocked", start)
        bind = source[start:end]
        retained = bind.index("OwnerImageBindRollbackFailedRetained")
        cleanup = bind.index("OwnerImageBindFailedRolledBack")
        self.assertLess(retained, cleanup,
                        "retained VM mappings must fault and preserve their storage")
        retained_branch = bind[retained:cleanup]
        self.assertIn("storage->ownerFaulted = true", retained_branch)
        self.assertIn("return false", retained_branch)
        self.assertNotIn("delete_area(storage->drawArea)", retained_branch)
        rollback = bind[cleanup:]
        for operation in (
                "storage->drawSegments[0] = {}",
                "storage->drawSegmentCount = 0",
                "storage->drawGpu = 0",
                "delete_area(storage->drawArea)",
                "storage->drawArea = -1",
                "storage->drawAddress = NULL",
                "storage->drawBytes = 0",
                "storage->drawMappingBytes = 0"):
            self.assertIn(operation, rollback,
                          "rollback-success cleanup must reset " + operation)

    def test_submit_never_accesses_the_planner_after_disposal(self):
        source = SOURCE.read_text()
        start = source.index("RenderPrivateQueueSubmit(uint64")
        submit = source[start:source.index("\n}\n", start)]
        _, after_disposal = submit.split("preflight.Unset();")
        self.assertIn("transaction.imageInput = queueImage;", after_disposal)
        # The complete planner and its dynamic buffers are freed by Unset().
        # This covers every subsequent branch, including hardware-only paths
        # that the host image-preparation fixtures cannot reach.
        self.assertNotRegex(after_disposal, r"\bpreflight\s*(?:->|\.)")

    def test_bound_image_is_released_after_build_or_revalidation_failure(self):
        source = SOURCE.read_text()
        submit_start = source.index("RenderPrivateQueueSubmit(")
        submit = source[submit_start:]
        start = source.index("RenderQueuePrepareSingleDraw(RenderBufferSession*")
        prepare = source[start:source.index("\n}\n", start)]
        self.assertIn("bool& drawImageBound", prepare)
        bind = prepare.index("drawImageBound = RenderQueueBindDrawImageForLease(")
        build = prepare.index("Snapshot::BuildDraw(", bind)
        call = submit.index("drawImageBuilt = RenderQueuePrepareSingleDraw(")
        self.assertIn("preflight.Get(), drawImageBound", submit[call:submit.index(";", call)])
        cleanup_match = re.search(
            r"RenderQueueReleaseDrawImageLocked\(session, storage,\s*"
            r"releasedBeforeStore \? 0 : lease,\s*false\)", submit)
        self.assertIsNotNone(cleanup_match,
                             "safe-abort cleanup must release the bound draw image")
        cleanup = cleanup_match.start()
        setup_bind = submit.index("RenderQueueBindSetupImageForLease(")
        cleanup_context = submit[cleanup - 500:cleanup]
        self.assertIn("drawImageBound = RenderQueueBindSetupImageForLease(", submit,
                      "successful setup image VM bind must be recorded")
        self.assertLess(bind, build,
                        "the VM-bound image is constructed before BuildDraw validation")
        self.assertLess(setup_bind, cleanup,
                        "failed setup image construction must flow through cleanup")
        self.assertIn("if (drawImageBound && !storage->ownerFaulted", cleanup_context,
                      "prepublication cleanup must release every bound image")
        self.assertLess(call, cleanup,
                        "failed BuildDraw must flow through bound-image cleanup")


if __name__ == "__main__":
    unittest.main()
