#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

cd "$(dirname "$0")"

server_pid=""
client1_pid=""
client2_pid=""

cleanup() {
    for pid in "$client1_pid" "$client2_pid" "$server_pid"; do
        if [[ -n "$pid" ]]; then
            kill "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
        fi
    done
}

trap cleanup EXIT

task="$(basename "$PWD")"
socket="/tmp/task${task}_$(id -u).sock"

if [[ -e "$socket" ]]; then
    echo "Socket already exists: $socket"
    echo "Stop the previous server first."
    exit 1
fi

./server &
server_pid=$!

for i in 1 2 3 4 5; do
    if [[ -S "$socket" ]]; then
        break
    fi
    sleep 1
done

if [[ ! -S "$socket" ]]; then
    echo "Server failed to start."
    exit 1
fi

(
    perl -e '
        $| = 1;
        srand();

        for (1..500) {
            my $count = 1 + int(rand(50));
            print "a" x $count;
            select(undef, undef, undef, rand(0.01));
        }

        print "\n";
    ' | ./client
) &
client1_pid=$!

(
    perl -e '
        $| = 1;
        srand();

        for (1..500) {
            my $count = 1 + int(rand(50));
            print "b" x $count;
            select(undef, undef, undef, rand(0.01));
        }

        print "\n";
    ' | ./client
) &
client2_pid=$!

wait "$client1_pid"
client1_pid=""

wait "$client2_pid"
client2_pid=""

echo
echo "Both clients finished."