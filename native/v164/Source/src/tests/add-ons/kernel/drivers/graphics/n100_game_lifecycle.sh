#!/bin/sh
# SPDX-License-Identifier: MIT
# One launch only. The outer job owns package checks, process environment,
# shutdown and further qualification. No transition without explicit policy.
set -u
umask 077
[ "$#" = 3 ] || exit 2
root=$1
name=$2
policy=$3
case "$policy" in collect|controlled-success|controlled-reject|controlled-either) ;; *) exit 2;; esac
case "$name" in ''|*[!a-zA-Z0-9_]*) exit 2;; esac
case "$root" in /*) ;; *) exit 2;; esac
receipt=/boot/home/v91-session-receipts.sh
transition=/boot/home/n100_lifecycle_transition
logs=/var/log
[ -x ./launch-first-level.sh ] && [ -f "$receipt" ] || exit 2
[ ! -e "$root/engine.log" ] && [ ! -e "$root/session-lifecycle" ] || exit 2
(set -C; printf '%s\n' "$policy" >"$root/transition.policy") || exit 2
echo "GAME_START name=$name policy=$policy us=$(system_time)"
timeout -k 15 210 sh "$receipt" run "$root" "$name" ./launch-first-level.sh >"$root/engine.log" 2>&1 &
child=$!

# Capture the open record independently before rotation. A short failed
# launch is also recoverable from the after-close snapshot alone.
(
    for attempt in 1 2 3 4 5 6 7 8 9 10; do
        sleep 1
        if [ -s "$root/$name.team" ]; then
            team=$(cat "$root/$name.team") || exit 1
            case "$team" in ''|*[!0-9]*) exit 1;; esac
            if grep -Eq "^KERN: intel_memory_owner: lifecycle event=queue_create .* team=$team queue=" "$logs/syslog" "$logs/syslog.1" 2>/dev/null; then
                sh "$receipt" capture "$root" sustained-start "$logs"
                exit $?
            fi
        fi
        kill -0 "$child" 2>/dev/null || exit 1
    done
    exit 1
) >"$root/live.log" 2>&1 &
monitor=$!
wait "$child"
status=$?
echo "GAME_EXIT code=$status us=$(system_time)"
printf '%s\n' "$status" >"$root/$name.status" || exit 9
wait "$monitor"
echo "START_CAPTURE status=$?"
stop() {
    echo "TRANSITION_SKIPPED reason=$1"
    [ "$status" = 0 ] && exit 9
    exit "$status"
}
sleep 2
sh "$receipt" capture "$root" after-final-close "$logs" || stop capture
ps >"$root/teams-after.log" || stop ps
if [ "$policy" = collect ]; then
    echo "COLLECT_ONLY"
    exit "$status"
fi
team=$(cat "$root/$name.team") || stop team
case "$team" in ''|0|*[!0-9]*) stop team;; esac
# Require the game team gone and require a recognizable ps listing.
grep -Eq '^Team +Id +#Threads +Gid +Uid' "$root/teams-after.log" || stop ps-format
if grep -Eq " +$team +[0-9]+ +[0-9]+ +[0-9]+ *$" "$root/teams-after.log" ||
   grep -Eq '(^|/)quake2( |$)' "$root/teams-after.log"; then stop active-team; fi

# Session number and queue must come from this exec token. Use only complete
# lines from the rotation-aware snapshots. The host rechecks every boundary.
readlogs() {
    dir="$root/session-lifecycle/$1"
    (cd "$dir" && sha256sum -c archive.sha256 >/dev/null) || return 1
    if [ -f "$dir/syslog.1" ]; then cat "$dir/syslog.1" || return 1; fi
    cat "$dir/syslog"
}
launch=$(cat "$root/$name.launch") || stop token
printf '%s\n' "$launch" | grep -Eq "^$name-[0-9]{8}T[0-9]{6}Z-$team$" || stop token
work="$root/session-lifecycle"
raw="$work/close.log"
readlogs after-final-close >"$raw" || stop logs
open=$raw
if [ -f "$work/sustained-start/archive.sha256" ]; then
    open="$work/open.log"
    readlogs sustained-start >"$open" || stop logs
fi
begin="renkumark workload start token=$launch"
if grep -Fq '<DROP>' "$open"; then stop missing-log; fi
[ "$(grep -Fc "$begin" "$open")" = 1 ] || stop launch
creation=$(sed -n "/$begin/,\$p" "$open" | grep -E "^KERN: intel_memory_owner: lifecycle event=queue_create time_us=[0-9]+ session=[0-9]+ team=$team queue=[0-9]+$") || stop queue
[ "$(printf '%s\n' "$creation" | wc -l)" -eq 1 ] || stop queues
session=$(printf '%s\n' "$creation" | sed 's/.* session=\([0-9]*\) .*/\1/')
queue=${creation##*=}
[ "$session" -gt 0 ] && [ "$queue" -gt 0 ] || stop owner
[ "$(grep -Ec "^KERN: intel_memory_owner: lifecycle event=session_open .* session=$session team=$team$" "$open")" = 1 ] || stop session
close="^KERN: intel_memory_owner: device-used buffer session close requested id=$session team=$team status=0 time_us=[0-9]+$"
[ "$(grep -Ec "$close" "$raw")" = 1 ] || stop close
grep -Eq '^KERN: private RCS transaction result queue=[1-9][0-9]* sequence=[1-9][0-9]* ok=1 stage=8 error=0 outcome=1 published=1 activated=1 switched_away=1 cookie=1 idle_error_clear=1 output_written=[01] tlb_invalidated=1 root_retired=1 root_released=1 resources_retained=0$' "$raw" || stop completed
if grep -Eq "^KERN: intel_memory_owner: buffer session reclaimed id=$session |<DROP>|resources_retained=1|owner_faulted=1" "$raw"; then stop state; fi
[ "$(grep -c 'Vulkan teardown device idle wait' "$root/engine.log")" = 1 ] || stop idle-count
if [ "$status" = 0 ] &&
   grep -Fxq 'Vulkan teardown device idle wait: VkResult=0' "$root/engine.log"; then
    case "$policy" in controlled-success|controlled-either) ;; *) stop policy;; esac
    for record in transaction_submit gpu_complete root_release transaction_retire ticket_release; do
        [ "$(grep -Ec "^KERN: intel_memory_owner: lifecycle event=$record time_us=[0-9]+ session=$session team=$team queue=$queue " "$raw")" = 1 ] || stop retirement
    done
    if grep -Eq 'private RCS submit failed|private RCS transaction result .* ok=0' "$raw"; then stop failure; fi
    branch=success
elif [ "$status" = 1 ] &&
    grep -Fxq 'Vulkan teardown device idle wait (partial init): VkResult=-4' "$root/engine.log"; then
    case "$policy" in controlled-reject|controlled-either) ;; *) stop policy;; esac
    [ "$(grep -Fc "$begin" "$raw")" = 1 ] || stop start
    [ "$(grep -Fc 'private RCS submit failed' "$raw")" = 1 ] || stop failures
    grep -Eq '^KERN: intel_memory_owner: private RCS submit failed status=-[0-9]+ stage=preflight diagnostic=36 setup=0 image_built=0 image_bound=0 owner_faulted=0 retire_active=1$' "$raw" || stop unsafe-rejection
    [ "$(grep -Ec "^KERN: intel_memory_owner: private RCS draw preflight trace queue=$queue " "$raw")" = 1 ] || stop trace
    if grep -Eq 'private RCS transaction result .* ok=0' "$raw"; then stop failed-transaction; fi
    branch=reject
else
    stop idle-or-status
fi
[ "$(grep -Ec '^KERN: intel_memory_owner: device-used buffer session close requested ' "$raw")" = 1 ] || stop ambiguous-close
echo "TRANSITION mode=$branch team=$team session=$session queue=$queue us=$(system_time)"
rc=0
"$transition" quiesce >"$root/quiesce.log" 2>&1 &&
    "$transition" resume >"$root/resume.log" 2>&1 || rc=10
sleep 2
sh "$receipt" capture "$root" after-quiescence "$logs" || rc=11
echo "TRANSITION_END rc=$rc us=$(system_time)"
[ "$status" = 0 ] || exit "$status"
exit "$rc"
