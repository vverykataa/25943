#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

cd "$(dirname "$0")"

runs=5
bytes_per_client=500500
total_bytes=$((bytes_per_client * 2))

benchmark() {
    local task="$1"
    local total_time=0

    cd "$task"

    echo
    echo "Task $task"

    for ((run=1; run<=runs; run++)); do
        local socket="/tmp/task${task}_$(id -u).sock"

        if [[ -e "$socket" ]]; then
            echo "Socket already exists: $socket"
            exit 1
        fi

        ./server >/dev/null 2>/dev/null &
        local server_pid=$!

        local ready=0

        for ((i=0; i<50; i++)); do
            if [[ -S "$socket" ]]; then
                ready=1
                break
            fi
            sleep 0.1
        done

        if [[ "$ready" -eq 0 ]]; then
            echo "Server failed to start"
            kill "$server_pid" 2>/dev/null || true
            exit 1
        fi

        local start
        start=$(perl -MTime::HiRes=time -e 'print time')

        (
            perl -e '
                for (1..500) {
                    print "a" x 1000, "\n";
                }
            ' | ./client >/dev/null 2>/dev/null
        ) &
        local client_a=$!

        (
            perl -e '
                for (1..500) {
                    print "b" x 1000, "\n";
                }
            ' | ./client >/dev/null 2>/dev/null
        ) &
        local client_b=$!

        wait "$client_a"
        wait "$client_b"

        local end
        end=$(perl -MTime::HiRes=time -e 'print time')

        kill "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true

        local elapsed
        elapsed=$(awk -v a="$start" -v b="$end" \
            'BEGIN { printf "%.6f", b-a }')

        local speed
        speed=$(awk -v bytes="$total_bytes" -v t="$elapsed" \
            'BEGIN { printf "%.1f", bytes/t }')

        printf "Run %d: %s s, %s bytes/s\n" \
            "$run" "$elapsed" "$speed"

        total_time=$(awk -v a="$total_time" -v b="$elapsed" \
            'BEGIN { print a+b }')
    done

    local average
    average=$(awk -v total="$total_time" -v n="$runs" \
        'BEGIN { printf "%.6f", total/n }')

    printf "Average task %s: %s s\n" "$task" "$average"

    cd ..

    if [[ "$task" == "31" ]]; then
        avg31="$average"
    else
        avg32="$average"
    fi
}

benchmark 31
benchmark 32

echo
echo "Comparison:"
echo "poll(): $avg31 s"
echo "POSIX AIO: $avg32 s"

awk -v p="$avg31" -v a="$avg32" '
BEGIN {
    if (p < a)
        printf "Faster method: poll() (%.2fx)\n", a/p;
    else if (a < p)
        printf "Faster method: POSIX AIO (%.2fx)\n", p/a;
    else
        print "Both methods have equal time";
}'