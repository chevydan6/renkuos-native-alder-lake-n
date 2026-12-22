#!/bin/bash
# SPDX-License-Identifier: MIT
# Use only temporary host directories and the Haiku host package tool.
set -euo pipefail
: "${TMPDIR:?set a scratch directory}"
app=$(cd "$1" && pwd)
base=$(realpath "$2")
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
vol="$work/Mock N100"
pkgs="$vol/system/packages"
system=haiku-r1~beta6_hrev60072_975_dirty-1-x86_64.hpkg
mkdir -p "$pkgs" "$work/bin"
setup() { bash "$app/setup.sh" "$1" "$vol"; }
reject() { if "$@" >"$work/negative.log" 2>&1; then echo "Unexpected success: $*"; exit 1; fi; }
reject bash "$app/setup.sh" check /
reject setup install
echo unsupported > "$pkgs/$system"
reject setup install
cp -f "$base" "$pkgs/$system"
ln -s "$base" "$pkgs/mesa_anv.hpkg"
reject setup install
unlink "$pkgs/mesa_anv.hpkg"
touch "$pkgs/mesa_anv-other.hpkg"
reject setup install
unlink "$pkgs/mesa_anv-other.hpkg"
echo previous > "$pkgs/mesa_anv.hpkg"
setup check
initial=$(cd "$pkgs";sha256sum *.hpkg)
setup install
cmp "$pkgs/mesa_anv.hpkg" "$app/payload/mesa_anv.hpkg"
cmp "$pkgs/vulkan_loader.hpkg" "$app/payload/vulkan_loader.hpkg"
mkdir "$work/old" "$work/new"
package extract -C "$work/old" "$base"
package extract -C "$work/new" "$pkgs/$system"
for f in add-ons/kernel/bus_managers/intel_memory_owner add-ons/kernel/drivers/bin/intel_extreme add-ons/kernel/busses/agp_gart/intel; do
    cmp "$work/new/$f" "$app/modules/$f"
    cp -f "$work/new/$f" "$work/old/$f"
done
diff -qr --no-dereference "$work/old" "$work/new"
reject setup install
echo modified >> "$pkgs/mesa_anv.hpkg"
reject setup restore
cp "$app/payload/mesa_anv.hpkg" "$pkgs/mesa_anv.hpkg"
setup restore
[[ "$initial" == "$(cd "$pkgs";sha256sum *.hpkg)" ]]
mv "$vol/N100-V165.backup" "$work/first-backup"
export REAL_MV=$(command -v mv)
cat >"$work/bin/mv" <<'SH'
#!/bin/bash
case "$*" in */new/mesa_anv.hpkg*) exit 5;; esac
exec "$REAL_MV" "$@"
SH
chmod +x "$work/bin/mv"
export PATH="$work/bin:$PATH"
reject setup install
grep -F 'original packages were restored' "$work/negative.log"
[[ "$initial" == "$(cd "$pkgs";sha256sum *.hpkg)" ]]
echo "PASS: verified package delta, conflicts, install, restore, rollback after interrupted replacement"
