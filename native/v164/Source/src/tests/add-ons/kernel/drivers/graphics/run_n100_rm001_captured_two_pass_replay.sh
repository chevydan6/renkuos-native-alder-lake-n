#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 1 || ! -f "$1" ]]; then
    echo "usage: run_n100_rm001_captured_two_pass_replay.sh RM001_BATCH.bin" >&2
    exit 2
fi
root=$(cd "$(dirname "$0")/../../../../../../" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/n100-rm001-two-pass.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-c++}" -std=c++11 -Wall -Wextra -Werror -pedantic \
    -I"$root/src/add-ons/kernel/bus_managers/intel_memory_owner" \
    "$root/src/tests/add-ons/kernel/drivers/graphics/intel_n100_rm001_captured_two_pass_replay.cpp" \
    -o "$tmp/replay"
"$tmp/replay" "$1"
echo "PASS captured RM001 two-pass analyzer replay"
