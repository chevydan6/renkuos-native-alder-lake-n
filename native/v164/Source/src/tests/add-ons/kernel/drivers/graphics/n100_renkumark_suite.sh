#!/bin/sh
# Installed as /boot/home/v91-suite.sh by the existing launch job.
umask 077
export PATH=/boot/system/bin:/bin
if [ "$#" -ne 0 ]; then
    echo "Usage: $0" >&2
    exit 2
fi
root=/boot/home/v91-results
mkdir "$root" || exit 1
exec >"$root/probe.log" 2>&1
finish() {
    result=$?
    trap - EXIT HUP INT TERM
    cp /var/log/syslog "$root/syslog-final" || result=1
    echo "V91_PROBE_EXIT $result"
    sync
    /boot/system/bin/shutdown
    exit "$result"
}
trap finish EXIT HUP INT TERM
sleep 55
cd /boot || exit 1
entries=$(wc -l < home/v91-runtime.sha256) || exit 1
transition=/boot/home/n100_lifecycle_transition
[ "$entries" -le 250 ] || exit 1
if [ "$entries" -eq 250 ]; then
    accel=system/add-ons/accelerants/intel_extreme.accelerant
    [ -f "$accel" ] && [ -x "$accel" ] && [ ! -L "$accel" ] || exit 1
    row=$(grep -nE '^[0-9a-f]{64}  system/add-ons/accelerants/intel_extreme[.]accelerant$' home/v91-runtime.sha256)
    case "$row" in
        250:879b3b6a9cd76995e01a1cf997a698230100061021a9d257388d12855da7d17e*) exit 1 ;;
        250:*) ;;
        *) exit 1 ;;
    esac
fi
if [ "$entries" -ge 249 ]; then
    settings=home/config/settings/kernel/drivers/kernel
    digest=1dba42e0af9118916244aef13abb49eab68218ead9c39dfa6195f7d3327c36bb
    [ -f "$settings" ] && [ ! -L "$settings" ] || exit 1
    [ "$(grep -nFx "$digest  $settings" home/v91-runtime.sha256)" = "249:$digest  $settings" ] || exit 1
fi
if [ "$entries" -ge 248 ]; then
    [ -x "$transition" ] && [ ! -L "$transition" ] || exit 1
    [ "$(grep -Ec '^[0-9a-f]{64}  home/n100_lifecycle_transition$' home/v91-runtime.sha256)" -eq 1 ] || exit 1
elif [ "$entries" -ne 247 ] || [ -e "$transition" ]; then
    exit 1
fi
sha256sum -c home/v91-runtime.sha256 || exit 1
sha256sum home/v91-runtime.sha256 > "$root/runtime-manifest.sha256" || exit 1
# Fixed placement is a private timing profile of the instrumented app.
# The standard application and independent depth witness must stay unpinned.
unset RENKUMARK_WORKER_PLACEMENT RENKUOS_WSI_PHASE
placement_app=49369391f2144bbbc33189bb37870dad5e4a72c5b409222ca4cf05adaed7bab0
fixed_worker=no
if [ "$entries" -ge 249 ] &&
   grep -Fxq "$placement_app  home/v73-app/renkumark" home/v91-runtime.sha256; then
    fixed_worker=yes
    # Only the private, panel-derived timing trial opts into phased WSI.
    # Apply the same WSI policy to the independent unpinned depth witness.
    if [ "$entries" -eq 249 ]; then
        export RENKUOS_WSI_PHASE=1
    fi
elif [ "$entries" -eq 250 ]; then
    exit 1
fi
mkdir "$root/shaders" "$root/granite-cache" || exit 1
unset VK_DRIVER_FILES VK_ADD_DRIVER_FILES
export ANV_DEBUG=shader-dump MDA_FILTER=anv-shaders
export RENKUOS_ANV_UPLOAD_CAPTURE_ONLY=1
export RENKUOS_PRIVATE_RCS=1 RENKUOS_EXPERIMENTAL_WSI=1 RENKUOS_ANV_TRACE=1
export MESA_SHADER_CACHE_DISABLE=true INTEL_SIMD_DEBUG=fs8 INTEL_DEBUG=nocompact
export VK_ICD_FILENAMES=/boot/system/data/vulkan/icd.d/intel_icd.x86_64.json
export RENKUMARK_ASSET_ROOT=/boot/home/v73-app
cd "$RENKUMARK_ASSET_ROOT" || exit 1
failures=0
sample_memory() {
    now=$(system_time) || return 1
    echo "SAMPLE $1 time_us=$now" && vmstat
}
sample_sustained() {
    for minute in 1 2 3 4 5 6 7 8 9; do
        sleep 60 && [ -d "$ram" ] && sample_memory "minute-$minute" || return 1
    done
    : > "$ram/sampled"
}
save_start() {
    # Hash exactly the RAM snapshot, then verify the persisted copy.
    early=session-lifecycle/sustained-start
    (cd "$ram/$early" && sha256sum syslog* capture.token > archive.sha256) &&
        mkdir -p "$root/$early" &&
        cp "$ram/$early/"* "$root/$early/" &&
        (cd "$root/$early" && sha256sum -c archive.sha256)
}
df "$root" > "$root/volume-before.log" || exit 1
run_workload() {
    workload="$1"
    export MDA_PREFIX="$workload" MDA_OUTPUT_DIR="$root/shaders/$workload"
    # Isolate Granite caches so each launch compiles and captures its own programs.
    export GRANITE_DEFAULT_CACHE_DIRECTORY="$root/granite-cache/$workload"
    mkdir "$MDA_OUTPUT_DIR" "$GRANITE_DEFAULT_CACHE_DIRECTORY" || exit 1
    unset INTEL_DECODE
    testid="$2"
    executable=${3:-./renkumark}
    unset RENKUMARK_WORKER_PLACEMENT
    if [ "$fixed_worker" = yes ] && [ "$executable" = ./renkumark ]; then
        export RENKUMARK_WORKER_PLACEMENT=3
    fi
    frame=${4:-30}
    timeout_seconds=${5:-90}
    duration_seconds=${6:-0}
    sample_memory "before-$workload" >> "$root/memory.log" || exit 1
    echo "BEGIN $workload $(date -u)"
    sync
    if [ "$duration_seconds" -gt 0 ]; then
        # The launch daemon mounts ramfs here. Never place the working
        # snapshot or the periodic memory samples on the results volume.
        ram=$(mktemp -d /var/shared_memory/renkumark.XXXXXX) || exit 1
        timeout "$timeout_seconds" sh /boot/home/v91-session-receipts.sh run "$root" "$workload" "$executable" --test "$testid" --capture-frame "$frame" --duration-seconds "$duration_seconds" --output "$root/$workload" >"$root/$workload.stdout" 2>&1 &
        child=$!
        # The 600-second render loop rotates both syslog generations.
        # Keep an early queue record and the previous launch's deferred close.
        sleep 1
        start_us=$(system_time) || failures=$((failures+1))
        sh /boot/home/v91-session-receipts.sh stage "$ram" sustained-start "$root"
        staged=$?
        end_us=$(system_time) || failures=$((failures+1))
        sample_sustained > "$ram/memory.log" &
        sampler=$!
        wait "$child"
        code=$?
        echo "START_RECEIPT begin_us=$start_us end_us=$end_us"
        # Don't wait out the sampling interval if the renderer exited early.
        if [ -f "$ram/sampled" ]; then
            wait "$sampler" && cat "$ram/memory.log" >> "$root/memory.log" || failures=$((failures+1))
        else
            failures=$((failures+1))
        fi
        [ "$staged" -eq 0 ] && save_start || failures=$((failures+1))
        rm -rf "$ram"
    else
        timeout "$timeout_seconds" sh /boot/home/v91-session-receipts.sh run "$root" "$workload" "$executable" --test "$testid" --capture-frame "$frame" --output "$root/$workload" >"$root/$workload.stdout" 2>&1
        code=$?
    fi
    echo "END $workload $code $(date -u)"
    echo "$code" >"$root/$workload.status"
    cp /var/log/syslog "$root/$workload.syslog" || exit 1
    if [ -f /var/log/syslog.1 ]; then cp /var/log/syslog.1 "$root/$workload.syslog.1" || exit 1; fi
    if [ "$code" -ne 0 ]; then failures=$((failures+1)); fi
    archive="$MDA_OUTPUT_DIR/$MDA_PREFIX.anv-shaders.mda.tar"
    if [ -s "$archive" ]; then
        sha256sum "$archive" >> "$root/shaders.sha256" || exit 1
    else
        echo "MISSING_SHADER_ARCHIVE $workload"
        failures=$((failures+1))
    fi
    sleep 3
    return "$code"
}
# Record loader selection once so discovery failures remain attributable.
export VK_LOADER_DEBUG=all
run_workload RM001-clean RM001 || exit 1
unset VK_LOADER_DEBUG
run_workload RM003-depth RM003 || exit "$failures"
run_workload RM003-witness RM003-v2-far-first /boot/home/v91-depth-witness 30 || exit "$failures"
run_workload RM002-frame0 RM002 ./renkumark 0 || exit "$failures"
run_workload RM002-frame30 RM002 ./renkumark 30 || exit "$failures"
run_workload RM004-blend RM004 || exit "$failures"
run_workload RM005-mrt RM005 ./renkumark 30
run_workload RM001-after-mrt RM001 ./renkumark || exit "$failures"
run_workload RM005-restart RM005 ./renkumark 30
export RENKUMARK_RM006_TRANSFORM_TRACE=1
run_workload RM006-frame0 RM006 ./renkumark 0
run_workload RM006-frame30 RM006 ./renkumark 30
run_workload RM006-restart RM006 ./renkumark 30
run_workload RM006-restart2 RM006 ./renkumark 30
run_workload RM006-restart3 RM006 ./renkumark 30
unset RENKUMARK_RM006_TRANSFORM_TRACE
run_workload RM001-after-light RM001 ./renkumark
if [ "$failures" -eq 0 ]; then
    echo "RUN_MODE qualification+sustained"
    # The current packaged RenkuMark accepts duration seconds up to 3600.
    # Add a 60-second timeout margin to the requested 600-second render loop.
    run_workload RM001-sustained RM001 ./renkumark 30 660 600
else
    echo "RUN_MODE qualification-only sustained=skipped failures=$failures"
fi
sample_memory after-final-close >> "$root/memory.log" || failures=$((failures+1))
sh /boot/home/v91-session-receipts.sh capture "$root" after-final-close || failures=$((failures+1))
# The final hardware context stays pinned until a trusted switch or reset.
# Only request the existing lifecycle transition after all children exited,
# the sustained run succeeded and the before-transition evidence was saved.
cycle_owner() {
    sync
    if "$transition" quiesce > "$root/quiesce$1.log" 2>&1 &&
       "$transition" resume > "$root/resume$1.log" 2>&1; then
        echo "LIFECYCLE ${2}quiesce+resume succeeded"
    else
        echo "LIFECYCLE ${2}transition failed"
        failures=$((failures+1))
    fi
}
if [ "$entries" -ge 248 ] && [ "$failures" -eq 0 ]; then
    cycle_owner "" ""
fi
sleep 5
sh /boot/home/v91-session-receipts.sh capture "$root" after-quiescence || failures=$((failures+1))
sample_memory after-quiescence >> "$root/memory.log" || failures=$((failures+1))

# Preserve the sustained close and first generation transition before
# launching a fresh process. Its context requires its own retirement proof.
if [ "$entries" -ge 249 ] && [ "$failures" -eq 0 ]; then
    run_workload RM001-post-resume RM001 ./renkumark 30
    sample_memory after-resume-close >> "$root/memory.log" || failures=$((failures+1))
    sh /boot/home/v91-session-receipts.sh capture "$root" after-resume-close || failures=$((failures+1))
    if [ "$failures" -eq 0 ]; then
        cycle_owner "-final" "final "
    fi
    sleep 5
    sh /boot/home/v91-session-receipts.sh capture "$root" after-resume-quiescence || failures=$((failures+1))
    sample_memory after-resume-quiescence >> "$root/memory.log" || failures=$((failures+1))
fi
df "$root" > "$root/volume-after.log" || failures=$((failures+1))
echo "WORKLOAD_FAILURES $failures"
exit "$failures"
