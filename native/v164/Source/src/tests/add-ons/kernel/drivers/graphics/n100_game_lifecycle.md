# Private N100 game lifecycle evidence

This is a one-launch evidence collector for the private Haiku test image. It has no build or boot hook. The supported administrative helper and the kernel remain responsible for transition admission, reset and reclamation.

## Guest integration

Use the existing outer job for the approved image, game and launcher hashes, writable launch directory, environment, logging, post-run files and shutdown. Include this new script in its verified overlay. Keep the installed `/boot/home/v91-session-receipts.sh` and `/boot/home/n100_lifecycle_transition` unchanged. The expected working directory contains `./launch-first-level.sh`. The outer job should supply its new empty results directory, log stdout and stderr in `probe.log`, and replace its prior START, game and transition section with one call.

```sh
status=0
sh /boot/home/n100_game_lifecycle.sh "$root" "$label" "$policy" || status=$?
vmstat >"$root/memory-after.log"
exit "$status"
```

Choose a unique label consisting of letters, digits and underscores. Select the policy explicitly in the controlled job. No input, relaunch, retry or automatic endurance run is implemented.

| Policy | Permitted helper invocation after exit |
|---|---|
| `collect` | None |
| `controlled-success` | After exit 0, full idle result 0 and final retirement receipts |
| `controlled-reject` | After exit 1, partial-init idle −4, preflight-only diagnostic 36 with no image, no owner fault and an active retire context |
| `controlled-either` | Whichever of the two preceding branches is established |

The 210-second timeout and 15-second kill grace apply only to the game. A timeout, unsupported error, active team, missing close, or inconsistent evidence blocks the helper path. A controlled branch calls quiesce once, then resume only if quiesce succeeds. A rejected game retains exit 1 even after confirmed reclamation. Archive the results in every outcome.

## Operator checks

Use a verified operator extraction. The external image and file checks must bind the guest files to `after-run.img`, verify the initial image identity and establish the actual game package. The verifier checks the detached digest, operator summary, confirmed power-on and returned image hash and records source hashes. Its boot label follows the existing operator convention of a lowercase launch label and the first 24 hex characters of SHA-256 over candidate digest text, LF and the raw power-on receipt.

```sh
python3 -B verify_n100_game_lifecycle.py "$operator" "$label" "$candidate_sha256"
```

Exit 0 means successful game exit, full idle and a correlated zero-resource reclaim. Both reset-assisted and unassisted reclamation can return 0. Exit 1 preserves a failed game or an unresolved close. Exit 2 indicates missing, inconsistent or unsupported evidence. Check rendering and input separately.

Read `game_exit`, `process_exit_us` and `game_idle_succeeded` separately from `reclaimed`. Use `unassisted_exit_and_reclamation` for a successful exit, idle and unassisted cleanup together. The broader `clean_exit_and_reclamation` can also be true after a reset.

| `reclamation_method` | Evidence |
|---|---|
| `unresolved` | The probe was reclaimed but the used session still lacks a receipt. |
| `unassisted` | A named `collect` launch with no transition records. The closing capture contains exactly one receipt for each session, in either order, after device close. Both timestamps fall in log order between close and launcher exit, inclusive. |
| `reset-assisted` | A controlled transition with a matching used-session receipt after confirmed reset and TLB invalidation. |

A failed game can have a verified receipt. Both exit-and-reclamation flags stay false. For verified receipts, `close_to_reclaim_us` measures from device close. A negative `process_exit_to_reclaim_us` means the owner reclaimed the session before the launcher recorded exit. A collect-only receipt later than that timestamp needs separate review.

The single-game verifier expects the unused probe receipt after the used-session close request in the closing log, including after log rotation. Its guest timestamp must fall between that request and process exit, inclusive. This matches the observed two-session teardown order. A different order needs separate review. The probe receipt alone cannot establish used-session reclamation.

The scope is one fresh boot, one device-unused probe session, one device-used session and one queue. The opening snapshot can be omitted only if the close snapshot still contains the opening records. An early preflight rejection needs the contiguous setup prefix. Setup-only work has no final detailed transaction receipt. Every retained result must show successful publication, switch-away, completion cookie, retirement, invalidation, root release and zero retained resources. A successful game also needs a matching, ordered final submit, completion, root-release, retire and ticket-release chain. The detailed used receipt must match the session, team, queue and last admitted transaction. For controlled resets it must follow the exact close snapshot and confirmed reset marker. For unassisted cleanup the verifier checks both captures for reset evidence and the closing log for intervening work. Log rotation can leave earlier gaps. The result describes final cleanup only. Missing evidence must remain unresolved.

Run `python3 -B -Werror test_n100_game_lifecycle.py -v` on a Linux host. The tests use a synthetic launcher, clock, logger, process list, syslog files and administrative helper. They exercise the real archive capture logic without touching a render or control device.

## Follow-up control workload

The separate offline verifier `verify_n100_followup_reclaim.py` covers a failed game followed by a recorded RM001 control. Its accepted evidence reports `game_reclamation_method=successor-assisted` and `control_reclamation_method=reset-assisted`. The game idle result is unknown. The game still failed.

The game receipt must appear after the first control transaction result and before any second submission. Only the last transaction carries detailed lifecycle timestamps. For a single control transaction the game receipt cannot predate its retirement. For multiple transactions it cannot postdate the final submission. The log order remains necessary in both cases.

The single-launch and follow-up verifiers do not qualify a normal game relaunch. Preserve separate close and final receipts for each used game session and report whether reclamation occurred before another launch, after its GPU work or following reset.

## Short game relaunch on one boot

The offline verifier `verify_n100_game_relaunch.py` checks two already
collected, named `collect` launches. It does not start a game or change
the single-launch collector. Use a verified extraction from one operator
image. The first evidence directory is `results` and the second is
`results/relaunch`. Keep both original capture archives. Verify the
extraction and the frozen game inventory externally before interpreting
the result.

```sh
python3 -B verify_n100_game_relaunch.py "$operator" "$first_label" "$second_label" "$candidate_sha256"
```

Exit 0 requires both successful exits, device idle and unassisted
reclamation of both used sessions. The second launch must start after the
first exit. Its closing log must retain the first launch through its
closing marker unchanged, with no intervening owner work, reset or lost
messages. Rotation is allowed if each generation and the required
history survive. Each launch needs its own team, unused probe and used
session. The verifier expects consecutive session IDs and queue handles.

Each queue starts at transaction 1. Global image and cookie sequences
continue across both launches. The final submission's root lease must
match the retirement records. Reclamation names the queue handle and
the local transaction number.

Exit 2 means the evidence did not establish this result. Inspect the
individual launch records for the reason. A missing receipt, reset or
successor work cannot establish unassisted cleanup. The result does not
establish rendering, movement, input or the ten-minute run. The existing
short launcher timeout remains unchanged.

## Reading renderer counters

Each single-launch result and each entry in the relaunch `runs` array
includes `renderer_frames`. The frozen Q2-050 renderer prints a summary
after its teardown idle check when it has submitted at least one frame.
A single valid report supplies `submit`, `completion` and `present`.
Equal positive counts yield `balanced`. A shortfall yields `unbalanced`.
A missing report yields `missing` with no counts. Repeated, malformed,
out-of-order or impossible reports yield `invalid` with no counts. A
report following failed partial initialization is also invalid.

The renderer counts pending frames as complete after successful device
idle. It counts both successful and suboptimal presentation calls.
These counters cannot establish visible pixels, level progression or
the duration of gameplay. They do not count staging uploads. The exit
code of the lifecycle verifier still concerns exit and reclamation.
