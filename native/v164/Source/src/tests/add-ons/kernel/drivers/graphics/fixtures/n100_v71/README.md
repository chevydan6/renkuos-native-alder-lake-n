# V71 RM001 frame-zero command evidence

Source: `generated/n100-v71-renkumark/physical/results/benchmark.log` in
`renkuos-native-integration`, SHA-256
`543a36f07e5dee975bd9996bc255e8464cc071e205bb7545c508ba70274388cc`.
The log's contiguous 940-dword command dump is copied byte-for-byte to
`frame-zero-command.bin` (3760 bytes, SHA-256
`ed40c184f2f65216f545a04e9f7054e4bd1e6499dd343c548b0c2b61dc3b5bb9`).
The final dword is `0x05000000`. `vm-binds.tsv` transcribes the 24
`RenkuOS ANV VM_BIND` lines preceding this submission in that log. The
command is handle 27 at GPU VA `0xeffeffff3000`, mapped for 8192 bytes.
The test's mapped-range callback checks command references against those
logged VA ranges; it does not supply the BO contents.

From a clean isolated checkout containing these fixtures, run:

```sh
src/tests/add-ons/kernel/drivers/graphics/run_n100_v71_frame_zero_analyzer_test.sh
```

The script verifies the command hash, compiles the current production
analyzer and owner snapshot headers into a fresh temporary host executable,
runs the assertions, and removes that executable. It does not use hardware.

## Evaluated command predicates

`AnalyzeStagedTwoPassDraw` returns `Success`, `staged.count=4`, and
`twoPass=true`. `ValidateTwoPassFetchRangeShape`, `ValidateTwoPassSbaShape`,
and `ValidateTwoPassSynchronizationOrder` all return true. There are five
scratch writes, no captured push-constant packets, and no CPS pointer or
sync packet. The `ReserveStagedCps` absent-pointer branch therefore returns
`kSuccess`.

| Operation | Draw | VS enabled | Fetches | Pixel table entries |
| --- | --- | ---: | ---: | ---: |
| 0 | scene clear | 0 | 2 | 1 |
| 1 | scene draw | 1 | 1 | 1 |
| 2 | present clear | 0 | 2 | 1 |
| 3 | present draw | 1 | 0 | 3 |

The dynamic-state references have a known SBA base `0x3c0000000` and
size-unit field `1048575` for all operations. Every referenced range lies
within this declared aperture. Ranges across operations are disjoint or
exact same-kind reuse; no cross-kind overlap triggers the planner's dynamic
alias rejection. The notably reused addresses are kind 1 at `0x3c0044040`,
kind 3 at `0x3c0044080`, kind 4 at `0x3c0048000`, and the present draw's
kind 1/3/4 references from the scene draw.

V71's four saved shader binaries match V70 by size and hash. Scene VS is
256 bytes (SHA-256 `bc49ede547109fdc79acd34432791f09a38b9e1bb658e02c3ec28dce51070dcc`),
scene FS is 160 bytes (`6a5a79c02631f449823e74630ecf01dd181855a283ef2938312aacab80f9a7a5`),
present VS is 320 bytes (`f44455c617959b6ccdbd9d0ada3db50fda464814da56cfd27aa3c8b3a83f8bf1`),
and present FS is 128 bytes (see the V71 shader manifest). The present pair
matches retained R7; the scene pair and no-push command shape differ from
the passing R7/R8 host surrogate fixture.

## Result boundary

V71 syslog records first scene submit rejection at preflight stage 36:
`operation=6` (`INTEL_RENDER_DRAW_PLAN`), `reason=3` (`kInvalidProof`),
`operand=0xeb0` (3760 command bytes), `image_built=0`, `image_bound=0`.
Bootstrap submissions of 320 and 240 bytes had already succeeded. The
regression proves the command-derived predicates above; it cannot identify
which remaining `kInvalidProof` predicate failed. The logs do not retain
actual scene/present target metadata and descriptors, sampled resolver
records, sampler and border bytes, frozen BO contents/ownership, or the exact
clear FS bytes. Those inputs are required for target-chain, sampled-snapshot,
shader effect, and target-span/dependency proofs. No production validation
policy is changed by this fixture.
