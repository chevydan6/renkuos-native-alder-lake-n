#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"


class RenderQueueSampledPreflightOutputTest(unittest.TestCase):
    def test_output_metadata_lives_with_heap_owned_preflight_arrays(self):
        source = SOURCE.read_text()
        preflight_start = source.index("struct RenderQueuePreflight {")
        preflight_end = source.index("};", preflight_start)
        preflight = source[preflight_start:preflight_end]
        self.assertIn("IntelN100Gen12SampledResourceResolver::Output sampledOutput",
                      preflight)

    def test_resolver_output_pointers_are_reinitialized_on_every_preflight(self):
        source = SOURCE.read_text()
        start = source.index("RenderQueueResolveSampledResources(")
        end = source.index("static bool\nRenderQueueValidateDrawShaders", start)
        resolve = source[start:end]
        self.assertIn("Resolver::Output& output = preflight->sampledOutput", resolve)
        self.assertIn("output = {}", resolve)
        self.assertIn("output.pairs = preflight->sampledPairs", resolve)
        self.assertIn("output.records = preflight->sampledRecords", resolve)
        self.assertTrue("Resolver::Output output = {}" not in resolve,
                        "resolver output must reuse the heap-owned preflight arrays")

    def test_stage_input_output_and_staging_reach_plan_and_build(self):
        source = SOURCE.read_text()
        self.assertTrue(
            "IntelN100Gen12SampledResourceResolver::StageInput sampledInput"
            in source, "preflight must retain the resolver input")
        self.assertTrue("bool sampledInputValid" in source,
                        "preflight must track whether input is valid")
        sampled_stage = source[source.index("RenderQueueResolveSampledStage("):
                              source.index("RenderQueueResolveSampledResources(")]
        self.assertTrue("preflight->sampledInput = input" in sampled_stage,
                        "resolved sampled stage input must survive to planning")
        submit = source[source.index("RenderPrivateQueueSubmit("):]
        self.assertIn("drawImageBuilt = RenderQueuePrepareSingleDraw(", submit)
        start = source.index("RenderQueuePrepareSingleDraw(RenderBufferSession*")
        prepare = source[start:source.index("\n}\n", start)]
        compact = " ".join(prepare.split())
        self.assertIn("Snapshot::SampledResourceView sampledView", prepare)
        self.assertIn("sampledView = {&preflight->sampledInput, &preflight->sampledOutput,", compact)
        self.assertIn("storage->renderTargetMetadata[0], sampledView, plan)", compact)
        self.assertIn("storage->renderTargetMetadata[0], sampledView, lease,", compact)

    def test_sampled_revalidation_checks_relocated_owner_image(self):
        source = SOURCE.read_text()
        start = source.index("RenderQueueRevalidateOwnerImage(")
        end = source.index("struct RenderQueueSetupSnapshotContext", start)
        revalidation = source[start:end]
        self.assertTrue("ValidateSampledRelocations(image" in revalidation,
                        "owner image must be independently revalidated")
        self.assertTrue("preflight->drawPlan.sampled.enabled" in revalidation,
                        "sampled path must branch before legacy image checks")


if __name__ == "__main__":
    unittest.main()
