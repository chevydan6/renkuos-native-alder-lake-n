#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
app=$PWD
gui=0
if (( $# == 0 )); then
    gui=1
    choice=$(alert --warning "Experimental N100 V165 graphics installer

Use a separate mounted RenkuOS test volume. This utility leaves the running system and GPU access settings unchanged. Keep recovery media available." Cancel Install Restore) || :
    case "$choice" in Install) action=install;; Restore) action=restore;; *) exit 0;; esac
    target=$(filepanel -1 -k d -d / -t "Choose the root of the offline RenkuOS test volume") || exit 0
    confirm=$(alert --warning "$choice N100 V165 graphics packages on $target?

Close other package tools first. Keep the volume mounted until setup finishes." Cancel "$choice") || :
    [[ "$confirm" == "$choice" ]] || exit 0
elif (( $# == 2 )); then
    action=$1
    target=$2
else
    echo "Usage: bash setup.sh {check|install|restore} /path/to/offline-volume" >&2
    exit 2
fi
message() {
    printf '%s\n' "$2" >&2
    if (( gui )); then alert "$1" "$2" >/dev/null || :; fi
}
fail() { message --stop "$1"; exit 1; }
case "$action" in check|install|restore) ;; *) fail "Unknown operation.";; esac
[[ -n "$target" && -d "$target" ]] || fail "Select a volume root."
root=$(cd -P -- "$target" && pwd)
[[ "$root" != / && ! "$root" -ef /boot && "$root" != /boot/* ]] || fail "The running system cannot be a target."
pkg=$root/system/packages
backup=$root/N100-V165.backup
system=haiku-r1~beta6_hrev60072_975_dirty-1-x86_64.hpkg
names=("$system" mesa_anv.hpkg vulkan_loader.hpkg)
[[ -d "$pkg" && ! -L "$pkg" && ! -L "$root/system" && ! "$pkg" -ef /boot/system/packages ]] || fail "Select a separate RenkuOS volume with a real system/packages directory."
[[ ! -e "$pkg/administrative/activated-packages" ]] || fail "Explicit package activation lists are unsupported."
for cmd in package sha256sum cp mv mkdir sync rm; do
    command -v "$cmd" >/dev/null || fail "Missing required command $cmd."
done
hash() { local out; out=$(sha256sum < "$1") || return 1; printf '%s' "${out%% *}"; }
state() {
    local f=$1
    if [[ -L "$f" || ( -e "$f" && ! -f "$f" ) ]]; then return 1; fi
    if [[ -f "$f" ]]; then hash "$f"; else printf absent; fi
}
for path in "$pkg"/haiku-*.hpkg "$pkg"/mesa_anv*.hpkg "$pkg"/vulkan_loader*.hpkg; do
    [[ -e "$path" || -L "$path" ]] || continue
    case "${path##*/}" in "$system"|mesa_anv.hpkg|vulkan_loader.hpkg) ;; *) fail "Conflicting package $path";; esac
done
for n in "${names[@]}"; do state "$pkg/$n" >/dev/null || fail "Unsafe package path $n"; done
if [[ $action != restore ]]; then
    [[ ! -e "$backup" && ! -L "$backup" ]] || fail "Backup already exists. Restore it or archive it first."
    current=$(state "$pkg/$system")
    case "$current" in
        bc11193496e13cbe1ac1f208249dc3fea64cbf616b8ecee36407ad1ab19de0a2|1844887a133080100492f547fdad694a882783c1c3fbbf9d8e86b821769ce9bd|0ea4cfb20ecf4fd3948bbc8d1480be7dcc007b59c4ad3399ed27490d82e4bc7d|aadcfc1e95e04c4a332aa434b73522135a4ebe4f535e508e5d6e964e59891eef|ffaa8fa819de28542ddedc93b1c6beaa66f02d453e177e8ee6987d80d0cb19bb) ;;
        *) fail "Unsupported system package. Only the listed x86_64 RenkuOS N100 builds are supported.";;
    esac
    sha256sum -c payload.sha256 >/dev/null || fail "Installer integrity check failed."
    if [[ $action == check ]]; then echo "Compatible N100 system and verified V165 payload"; exit 0; fi
fi
umask 077
lock=$root/.n100-v165.lock
mkdir "$lock" || fail "The target is busy or read-only. Check for interrupted setup."
staged=$lock/new
restore_files() {
    local n before after live
    [[ -d "$backup" && ! -L "$backup" && -f "$backup/ready" ]] || return 1
    for n in "${names[@]}"; do
        before=$(cat "$backup/$n.before") || return 1
        after=$(cat "$backup/$n.after") || return 1
        live=$(state "$pkg/$n") || return 1
        [[ $live == "$before" || $live == "$after" ]] || return 1
        [[ $(state "$backup/$n") == "$before" ]] || return 1
        if [[ $before != absent ]]; then
            cp -p "$backup/$n" "$lock/$n" || return 1
            [[ $(hash "$lock/$n") == "$before" ]] || return 1
        fi
    done
    for n in "${names[@]}"; do
        if [[ -f "$lock/$n" ]]; then mv -f "$lock/$n" "$pkg/$n" || return 1
        else rm -f "$pkg/$n" || return 1; fi
        [[ $(state "$pkg/$n") == "$(cat "$backup/$n.before")" ]] || return 1
    done
    sync || return 1
}
publishing=0
created=0
finish() {
    local rc=$?
    trap - EXIT HUP INT TERM
    set +e
    if (( rc )); then
        if (( publishing )); then
            if restore_files; then message --stop "Install failed. The original packages were restored."
            else message --stop "Automatic restore failed. Keep this volume offline. Preserve $backup for recovery."; fi
        elif [[ $action == restore ]]; then
            message --stop "Restore did not complete. Keep the volume offline and check the backup and current package hashes."
        else
            if (( created )); then rm -rf -- "$backup"; fi
            message --stop "Preparation failed before activation. Check the package utility and free space."
        fi
    fi
    rm -rf -- "$lock"
    exit "$rc"
}
trap finish EXIT
trap 'exit 1' HUP INT TERM
if [[ $action == restore ]]; then
    restore_files
    message --info "Original packages restored. Backup retained in $backup."
    exit 0
fi
mkdir "$backup"
created=1
mkdir "$staged" "$lock/readback"
for n in "${names[@]}"; do
    before=$(state "$pkg/$n")
    printf '%s\n' "$before" > "$backup/$n.before"
    if [[ $before != absent ]]; then
        cp -p "$pkg/$n" "$backup/$n"
        [[ $(hash "$backup/$n") == "$before" ]]
    fi
done
[[ $(hash "$backup/$system") == "$current" ]]
cp -p "$backup/$system" "$staged/$system"
chmod u+w "$staged/$system"
owner=add-ons/kernel/bus_managers/intel_memory_owner
display=add-ons/kernel/drivers/bin/intel_extreme
gart=add-ons/kernel/busses/agp_gart/intel
package add -f -C "$app/modules" "$staged/$system" "$owner" "$display" "$gart"
package extract -C "$lock/readback" "$staged/$system" "$owner" "$display" "$gart" kernel_x86_64
(cd "$lock/readback" && sha256sum -c "$app/modules.sha256")
for n in mesa_anv.hpkg vulkan_loader.hpkg; do
    cp "$app/payload/$n" "$staged/$n"
    [[ $(hash "$staged/$n") == "$(hash "$app/payload/$n")" ]]
done
for n in "${names[@]}"; do
    chmod 644 "$staged/$n"
    hash "$staged/$n" > "$backup/$n.after"
    [[ $(state "$pkg/$n") == "$(cat "$backup/$n.before")" ]]
done
echo V165 > "$backup/ready"
sync
publishing=1
for n in vulkan_loader.hpkg mesa_anv.hpkg "$system"; do
    mv -f "$staged/$n" "$pkg/$n"
    [[ $(hash "$pkg/$n") == "$(cat "$backup/$n.after")" ]]
done
sync
publishing=0
message --info "V165 installed and verified on $root. Eject safely before boot. Keep $backup for Restore."
