#!/usr/bin/env bash
set -euo pipefail
script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../../../../" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/n100-v77-analyzer.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fixture="$script_dir/fixtures/v77/rm001-first-draw.bin"
if [[ $# -gt 1 ]]; then
    echo "usage: $0 [V77 benchmark.log]" >&2
    exit 2
fi
if [[ $# -eq 1 ]]; then
    python3 - "$1" "$tmp/v77-first-draw.bin" <<'PY'
import hashlib
import re
import sys
from pathlib import Path
source, destination = map(Path, sys.argv[1:])
words_by_start = {}
for line in source.read_text().splitlines():
    match = re.match(r"^RenkuOS ANV command dword=(\d+): ((?:[0-9a-fA-F]{8}(?: |$))+)$", line)
    if match:
        start = int(match.group(1))
        if start in words_by_start:
            raise SystemExit(f"duplicate command offset {start}")
        words_by_start[start] = [int(word, 16) for word in match.group(2).split()]
if "RenkuOS ANV: submit status=-2147483632 stage=36 bytes=3760" not in source.read_text():
    raise SystemExit("V77 retained report does not identify a 3760-byte failed submit")
if not re.search(r"RenkuOS ANV VM_BIND name=batch handle=30 address=0xeffeffff1000 bytes=8192", source.read_text()):
    raise SystemExit("V77 retained log lacks the batch handle/address preceding the dump")
expected_starts = list(range(0, 937, 8))
if sorted(words_by_start) != expected_starts:
    raise SystemExit(f"incomplete V77 command dump: got {len(words_by_start)} offsets")
words = []
for start in expected_starts:
    for index, word in enumerate(words_by_start[start]):
        if start + index != len(words):
            raise SystemExit("non-contiguous V77 command dwords")
        words.append(word)
if len(words) != 940:
    raise SystemExit(f"expected 940 dwords, got {len(words)}")
blob = b"".join(word.to_bytes(4, "little") for word in words)
if hashlib.sha256(blob).hexdigest() != "ed40c184f2f65216f545a04e9f7054e4bd1e6499dd343c548b0c2b61dc3b5bb9":
    raise SystemExit("V77 command dump digest mismatch")
destination.write_bytes(blob)
PY
    fixture="$tmp/v77-first-draw.bin"
fi
printf '%s  %s\n' ed40c184f2f65216f545a04e9f7054e4bd1e6499dd343c548b0c2b61dc3b5bb9 "$fixture" | sha256sum -c -
"${CXX:-c++}" -std=c++11 -Wall -Wextra -Werror -pedantic \
    -I"$root/src/add-ons/kernel/bus_managers/intel_memory_owner" \
    "$script_dir/intel_n100_v77_captured_two_pass_analyzer_test.cpp" \
    -o "$tmp/v77-analyzer"
"$tmp/v77-analyzer" "$fixture"
echo "PASS V77 captured batch production analyzer replay (21 range callbacks; owner-state replay unavailable)"
