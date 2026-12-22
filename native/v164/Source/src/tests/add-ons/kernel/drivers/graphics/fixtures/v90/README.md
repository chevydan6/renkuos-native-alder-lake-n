# Native RM005 command and state capture

The V81T N100 ANV log and the V90 N100 first-draw failure log contain identical 4,768-byte batches. The V81W retained binary also has SHA-256 `2e6c533a5530dc938b7b6e2a1f80ce7330c309404dfa7a00b6ee9c6c0d8c2ed3`. The V90 physical owner was built at `e02c93e2a298e00a4fd8960779b9c5206a7f8b73` and rejected the second clear at dword 466.

`rm005-state.json` preserves V81T bytes for six binding tables, eight surface descriptors, three SF_CLIP viewports and three scissor records. Its addresses come from the decoded V81T batch. The 25 VM_BIND address/size pairs appear in both boots. Original log SHA-256 digests are in the JSON. The retained logs are `generated/n100-v81t-operator/results/RM005.stdout` and `generated/n100-v90-operator/results/RM005-mrt.stdout`.

| Primitive dword | Recorded operation | Target or sampled input |
| ---: | --- | --- |
| 250 | Clear attachment A | 512 × 384 attachment A |
| 466 | Clear attachment B | 512 × 384 attachment B |
| 701 | Draw the scene | Both preceding targets, A then B |
| 926 | Clear the window image | 256 × 256 window |
| 1137 | Draw left half | A, x 0–127 |
| 1163 | Draw right half | B, x 128–255 |

The C++ replay calls the production command analyzer. Its host callback models addressability using the recorded intervals. All six primitives are non-indexed, and the analyzer checks vertex-fetch extents without reading vertex contents. Kernel session ownership, tickets, lease-backed copying, submission and retirement require the production owner integration test. The Python oracle follows the analyzer’s emitted references into the captured indirect bytes and checks attachment identity, footprint, viewport and scissor independently.

Run from the checkout root with a fresh project-local build directory.

```sh
python3 src/tests/add-ons/kernel/drivers/graphics/run_n100_rm005_staged_replay.py \
    --owner-root . --build-dir generated/rm005-staged-replay
```

Use `--sanitizer address` or `--sanitizer undefined` for instrumented runs. With V90 owner headers, `--legacy-owner --expect-v90-rejection` requires the exact original result. Omitting `--expect-v90-rejection` demonstrates the failing six-operation assertion.
