#!/usr/bin/env bash

if [ -z "$1" ]; then
    echo "usage: $0 <hostname|ip>"
    echo "example: $0 google.com"
    exit 1
fi

HOST="$1"
THREADS=4

if [ ! -x ./traceroute ]; then
    echo "traceroute binary not found — run 'make' first"
    exit 1
fi

if ! command -v traceroute > /dev/null 2>&1; then
    echo "system traceroute not found — install inetutils-traceroute or iputils-traceroute"
    exit 1
fi

echo "benchmarking my ./traceroute (${THREADS} threads) vs system traceroute on $HOST"
echo "----------------------------------------"

start=$(date +%s%N)
./traceroute "$HOST" "$THREADS" > /dev/null 2>&1
rc=$?
end=$(date +%s%N)
ms=$(( (end - start) / 1000000 ))
if [ "$rc" -ne 0 ]; then
    echo "mine (${THREADS} threads)   | wall time: ${ms} ms (run failed — need root?)"
else
    echo "mine (${THREADS} threads)   | wall time: ${ms} ms"
fi

start=$(date +%s%N)
traceroute "$HOST" > /dev/null 2>&1
rc=$?
end=$(date +%s%N)
ms=$(( (end - start) / 1000000 ))
if [ "$rc" -ne 0 ]; then
    echo "system traceroute         | wall time: ${ms} ms (run failed — need root?)"
else
    echo "system traceroute         | wall time: ${ms} ms"
fi

echo "----------------------------------------"


