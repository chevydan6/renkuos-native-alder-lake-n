#!/bin/bash
# SPDX-License-Identifier: MIT
# Write the V164 overlay as a patch against its pinned base, so it can be
# applied to a newer RenkuOS tree with `git apply -3` instead of copying
# whole files over it (which would revert newer changes in those files).
#
# Usage: bash make-patch.sh BASE_CHECKOUT OUTPUT.patch
#   BASE_CHECKOUT: a clean git checkout of https://github.com/chevydan6/Source
#   at the pinned revision below (README: Reconstruct the graphics sources).
set -euo pipefail
base_rev=d1c95db0420a50a429fef33d899baae22e6b0ce3
(( $# == 2 )) || { echo "Usage: bash make-patch.sh BASE_CHECKOUT OUTPUT.patch" >&2; exit 2; }
overlay=$(cd "$(dirname "$0")" && pwd)
base=$(cd "$1" && pwd)
out=$(realpath -m "$2")
[[ $(git -C "$base" rev-parse HEAD) == "$base_rev" ]] ||
    { echo "$base is not at $base_rev" >&2; exit 1; }
[[ -z $(git -C "$base" status --porcelain) ]] ||
    { echo "$base has local changes" >&2; exit 1; }
(cd "$overlay/Source" && sha256sum -c --quiet ../SHA256SUMS)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
git -C "$base" worktree add -q --detach "$work/tree" "$base_rev"
cp -a "$overlay/Source/." "$work/tree/"
git -C "$work/tree" add -A
git -C "$work/tree" diff --cached --binary --full-index "$base_rev" > "$out"
git -C "$base" worktree remove --force "$work/tree"
echo "Wrote $out ($(grep -c '^diff --git' "$out") files)"
