#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
: "${SDK:?}" "${CC:?}" "${PKG:?}" "${TMPDIR:?}"
src=$(cd "$(dirname "$0")" && pwd)
payload=$(cd "$1" && pwd)
mkdir "$2"
out=$(cd "$2" && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
app="$stage/apps/N100-V165"
mkdir -p "$app"
cp -R "$payload"/{modules,payload,licenses} "$app/"
cp "$src"/{setup.sh,payload.sha256,modules.sha256} "$app/"
cp "$src/PackageInfo" "$stage/.PackageInfo"
h=$SDK/boot/system/develop/headers
"$CC" --sysroot="$SDK" -I"$h" -I"$h/posix" -I"$h/os" -I"$h/config" -I"$h/glibc" \
    -I"$h/os/kernel" -I"$h/os/support" -L"$SDK/boot/system/develop/lib" \
    -Wall -Werror -O2 "$src/launcher.c" -o "$app/N100 Setup"
(cd "$app"; sha256sum -c payload.sha256)
"$PKG" create -C "$stage" "$out/renku_n100_setup-165.0-1-x86_64.hpkg"
(cd "$stage/apps" && zip -q -r "$out/N100-V165-x86_64.zip" N100-V165)
(cd "$out" && sha256sum *.hpkg *.zip > SHA256SUMS)
