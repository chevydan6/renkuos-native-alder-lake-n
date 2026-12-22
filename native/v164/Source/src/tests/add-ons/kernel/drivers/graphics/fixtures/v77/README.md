# V77 physical RM001 batch

The fixture contains all 940 little-endian dwords from the failed 3760-byte submission in the V77 physical benchmark.log. Its SHA-256 is ed40c184f2f65216f545a04e9f7054e4bd1e6499dd343c548b0c2b61dc3b5bb9.

Run the graphics test directory's run_n100_v77_captured_analyzer_test.sh with no arguments to replay this fixture. Pass the physical benchmark.log to extract the batch again and check its digest.

The analyzer identifies four primitive packets across two passes. The kernel preflight log prints the selected operation's draw count. The host callback records and accepts requested ranges. Ownership rejection is evidenced separately in the physical kernel log. The captured command bytes alone cannot reproduce the submission's live VM, ticket, and lease.
