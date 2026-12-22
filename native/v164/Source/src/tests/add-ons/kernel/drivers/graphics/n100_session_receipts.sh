#!/bin/sh
# Archive same-boot evidence without opening the render device.
# run RESULTS WORKLOAD PROGRAM ... is suitable as the child of timeout(1).
# capture RESULTS sustained-start|after-final-close|after-quiescence|after-resume-close|after-resume-quiescence [SYSLOG_DIRECTORY]
# stage RAM_DIRECTORY sustained-start RESULTS [SYSLOG_DIRECTORY] defers hashing.
set -eu
umask 077
mode=$1
root=$2
name=$3
shift 3
case "$name" in ''|.*|*[!a-zA-Z0-9_-]*) exit 2;; esac
case "$mode" in
run)
    [ "$#" -gt 0 ]
    # exec retains this process/team ID. The start marker bounds kernel
    # records even if older boots left the same numeric team/session IDs.
    token="$name-$(date -u +%Y%m%dT%H%M%SZ)-$$"
    (set -C; printf '%s\n' "$$" > "$root/$name.team")
    (set -C; printf '%s\n' "$token" > "$root/$name.launch")
    # Retain the exact argv passed through this exec wrapper. Each argument
    # occupies one line; the suite's labels, paths, and options forbid newlines.
    newline='
'
    for argument do
        case "$argument" in *"$newline"*) exit 2;; esac
    done
    (set -C; printf '%s\n' "$@" > "$root/$name.argv")
    logger -p user.notice "renkumark workload start token=$token"
    exec "$@"
    ;;
capture|stage)
    if [ "$mode" = stage ]; then
        [ "$name" = sustained-start ] || exit 2
        results=$1
        shift
    fi
    case "$name" in sustained-start|after-final-close|after-quiescence|after-resume-close|after-resume-quiescence) ;; *) exit 2;; esac
    logs=${1:-/var/log}
    base="$root/session-lifecycle"
    mkdir -p "$base"
    [ ! -e "$base/$name" ] || exit 1
    stage=$(mktemp -d "$base/.$name.XXXXXX")
    trap 'rm -rf "$stage"' EXIT
    trap 'exit 1' HUP INT TERM
    if [ "$mode" = stage ]; then
        # Wait for the queue and its predecessor's deferred reclaim before
        # putting the capture marker into the asynchronously written log.
        previous=$(cat "$results/RM001-after-light.team")
        for attempt in 1 2 3 4 5; do
            if [ -s "$results/RM001-sustained.team" ]; then
                team=$(cat "$results/RM001-sustained.team")
                if grep -Eq "lifecycle event=queue_create .* team=$team queue=" "$logs/syslog" "$logs/syslog.1" &&
                   grep -Eq "buffer session reclaimed .* team=$previous device_used=1 " "$logs/syslog" "$logs/syslog.1"; then
                    break
                fi
            fi
            [ "$attempt" -lt 5 ] || exit 1
            sleep 1
        done
    fi
    token="$name-$(date -u +%Y%m%dT%H%M%SZ)-$$"
    logger -p user.notice "renkumark session capture token=$token"
    # Copy all generations. Retry if syslogd rotates the active inode during
    # capture or its asynchronous writer has yet to persist the marker.
    for attempt in 1 2 3 4 5; do
        scratch="$stage/$attempt"
        mkdir "$scratch"
        first=$(ls -i "$logs/syslog") || exit 1
        valid=true
        for log in "$logs"/syslog.[0-9]* "$logs/syslog"; do
            [ -f "$log" ] || continue
            basefile=${log##*/}
            case "$basefile" in syslog) ;; *) suffix=${basefile#syslog.}; case "$suffix" in *[!0-9]*) continue;; esac;; esac
            cp "$log" "$scratch/$basefile" || valid=false
        done
        last=$(ls -i "$logs/syslog") || valid=false
        if "$valid" && [ "$first" = "$last" ] && grep -Fq "renkumark session capture token=$token" "$scratch"/syslog*; then
            printf '%s\n' "$token" > "$scratch/capture.token"
            if [ "$mode" = stage ]; then
                mv "$scratch" "$base/$name"
                exit 0
            fi
            (cd "$scratch" && sha256sum syslog* capture.token > archive.sha256)
            mv "$scratch" "$base/$name"
            sync
            exit 0
        fi
        sleep 1
    done
    exit 1
    ;;
*) exit 2;;
esac
