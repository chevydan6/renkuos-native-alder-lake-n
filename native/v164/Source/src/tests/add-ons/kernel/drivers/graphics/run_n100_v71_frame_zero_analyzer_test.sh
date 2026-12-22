#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
source_root=$(cd "$script_dir/../../../../../.." && pwd)
fixture_dir="$script_dir/fixtures/n100_v71"
test_sha=ed40c184f2f65216f545a04e9f7054e4bd1e6499dd343c548b0c2b61dc3b5bb9
actual_sha=$(sha256sum "$fixture_dir/frame-zero-command.bin" | cut -d ' ' -f 1)
test "$actual_sha" = "$test_sha"

build_dir=$(mktemp -d)
trap 'rm -rf "$build_dir"' EXIT
"${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra \
	-I "$source_root/src/add-ons/kernel/bus_managers/intel_memory_owner" \
	"$script_dir/intel_n100_v71_frame_zero_analyzer_test.cpp" \
	-o "$build_dir/v71-frame-zero-analyzer"
"$build_dir/v71-frame-zero-analyzer" \
	"$fixture_dir/frame-zero-command.bin" "$fixture_dir/vm-binds.tsv"
echo 'PASS V71 captured frame-zero analyzer shape'
