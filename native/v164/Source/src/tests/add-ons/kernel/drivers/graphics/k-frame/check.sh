#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
test "$#" -ge 1 && test "$#" -le 18
capture=$(realpath "$1")
suites=(mesh_bindings indexed rebind frame fetch inputs vm extent)
if [[ $# -ge 2 ]]; then
    mesh=$(realpath "$2")
    echo "fbd1c6998155887fc1c5b33ea32dc67b5e105e62f872a2773ce3920cae87854e  $mesh" | sha256sum -c -
    suites+=(mesh)
fi
echo "16f828bcddade7cc5639a7051b6ef9e6d00aad2962d6e0e943113547acbd5856  $capture" | sha256sum -c -
if [[ $# -ge 3 ]]; then
    log=$(realpath "$3")
    echo "cf14196a5e3775e5436ceda41f920d3ee2aefc0c446f7315b2502874130a09a0  $log" | sha256sum -c -
fi
if [[ $# -ge 4 ]]; then
    points=$(realpath "$4")
    echo "385666f0352af3c4a6c153a90fdb8b2b351ed568b4ac7d268dcffc404ebdbd25  $points" | sha256sum -c -
fi
if [[ $# -ge 5 ]]; then
    translucent=$(realpath "$5")
    echo "8819f1cfe04f7fb6fe4aa2951310a5a34f900835a0a97e8758add2b51b1e9443  $translucent" | sha256sum -c -
fi
if [[ $# -ge 6 ]]; then
    warp=$(realpath "$6")
    echo "956c06405c6a99ddd666f8afd5d387f064e1437ca98f802f1cbba94038852f62  $warp" | sha256sum -c -
fi
if [[ $# -ge 7 ]]; then
    dense=$(realpath "$7")
    echo "a34123ddea54bd0fe0c5bc9ca5d6e495117a19511ddaee1c25ef39d1272ddb68  $dense" | sha256sum -c -
fi
if [[ $# -ge 8 ]]; then
    av=$(realpath "$8")
    echo "aaded9023815e6bb0092e552f91f98277777c7120778e33a4149b86c8cf382b6  $av" | sha256sum -c -
fi
if [[ $# -ge 9 ]]; then
    aw=$(realpath "$9")
    echo "86c8772c2cf91bf5abc306f8f43b3d0f60302a5267ed1c6cce03ddb650554f8d  $aw" | sha256sum -c -
fi
if [[ $# -ge 10 ]]; then
    ay=$(realpath "${10}")
    echo "d6e22621a79fa8dd8a659f7f8cf3f91d56d5bd9f607fa73958d809de459b74d6  $ay" | sha256sum -c -
fi
if [[ $# -ge 11 ]]; then
    az=$(realpath "${11}")
    echo "4c991e3d813239f95f8db326a12f390ec6640b62c098d6897079bc7bb64d45ee  $az" | sha256sum -c -
    suites+=(az)
fi
if [[ $# -ge 12 ]]; then
    ba=$(realpath "${12}")
    echo "15d5d2eeec8ce4104f70ce4e87f04170778b99ace275401d3374643a8d084722  $ba" | sha256sum -c -
    suites+=(ba)
fi
if [[ $# -ge 13 ]]; then
    be=$(realpath "${13}")
    echo "d146541dec563bd3c231f740b07f2504e94478f16b2c657bd2ab1dd7297f4985  $be" | sha256sum -c -
    suites+=(be)
fi
if [[ $# -ge 14 ]]; then
    bf=$(realpath "${14}")
    echo "966f3a667b218c7e67eeca8535c2e6da2be1f09b5d12b40c777a204d8f2cf5c4  $bf" | sha256sum -c -
    suites+=(bf)
fi
if [[ $# -ge 15 ]]; then
    bf156=$(realpath "${15}")
    echo "b9b415699995d7341abea6ae4ed4697176e089893f6ee46026c31936e60b7302  $bf156" | sha256sum -c -
    suites+=(bf156)
fi
if [[ $# -ge 16 ]]; then
    bg=$(realpath "${16}")
    echo "80688544846debbcf893b0c19c82be2fa9aaca4c5d1139ba8af3c4a06fd3de58  $bg" | sha256sum -c -
fi
if [[ $# -ge 17 ]]; then
    large=$(realpath "${17}")
    echo "c72eec2e4f3942e80dbf2dbdfc3b9f89dbf4a486df6b5c846c3d0a69fa1f3195  $large" | sha256sum -c -
fi
if [[ $# -ge 18 ]]; then
    bi=$(realpath "${18}")
    echo "969695b837edc51653e3bef5b3efc458353f7a4cb90d432f88cb0ac07074ce75  $bi" | sha256sum -c -
fi
cd "$(dirname "$0")"
owner=$(git rev-parse --show-toplevel)/src/add-ons/kernel/bus_managers/intel_memory_owner
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
ulimit -c 0
if [[ $# -ge 3 ]]; then
    python3 mesh_programs.py "$log" "$build/programs.bin"
fi
for mode in normal address undefined; do
    flags=(-O2)
    if [[ $mode != normal ]]; then flags=(-O1 -fsanitize="$mode" -fno-sanitize-recover=all); fi
    for suite in "${suites[@]}"; do
        echo "$mode $suite"
        clang++ -std=c++17 -Wall -Wextra -Werror "${flags[@]}" -I"$owner" "${suite}_test.cpp" -o "$build/test"
        input=$capture
        if [[ $suite == bf ]]; then input=$bf; fi
        if [[ $suite == bf156 ]]; then input=$bf156; fi
        if [[ $suite == be ]]; then input=$be; fi
        if [[ $suite == az ]]; then input=$az; fi
        if [[ $suite == ba ]]; then input=$ba; fi
        if [[ $suite == mesh ]]; then input=$mesh; fi
        "$build/test" "$input"
        if [[ $suite == bf156 && $# -ge 16 ]]; then "$build/test" "$bg" --bg; fi
        if [[ $suite == mesh && $# -ge 18 ]]; then "$build/test" --bi "$bi"; fi
        if [[ $suite == mesh && $# -ge 17 ]]; then "$build/test" --large "$large"; fi
        if [[ $suite == mesh && $# -ge 8 ]]; then "$build/test" --av-composite "$av"; fi
        if [[ $suite == mesh && $# -ge 10 ]]; then "$build/test" --ay-mesh "$ay"; fi
        if [[ $suite == mesh && $# -ge 9 ]]; then "$build/test" --aw-mesh "$aw"; fi
        if [[ $suite == mesh && $# -ge 4 ]]; then
            "$build/test" --points "$points" "$build/programs.bin"
            if [[ $# -ge 5 ]]; then
                "$build/test" --translucent "$translucent" "$build/programs.bin"
            fi
            if [[ $# -ge 6 ]]; then
                "$build/test" --warp "$warp" "$build/programs.bin"
                if [[ $# -ge 7 ]]; then
                    "$build/test" --dense "$dense" "$build/programs.bin"
                fi
                clang++ -std=c++17 -Wall -Wextra -Werror "${flags[@]}" -I"$owner" \
                    mesh_warped_uv_test.cpp -o "$build/uv"
                "$build/uv" "$build/programs.bin"
            fi
        fi
    done
    if [[ $# -ge 3 ]]; then
        for suite in mesh_samplers mesh_textures; do
            clang++ -std=c++17 -Wall -Wextra -Werror "${flags[@]}" -I"$owner" "${suite}_test.cpp" -o "$build/test"
            args=("$log" "$mesh")
            if [[ $suite == mesh_textures ]]; then args+=("$build/programs.bin"); fi
            "$build/test" "${args[@]}"
        done
    fi
done
