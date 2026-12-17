#!/bin/bash
# Build outside the source tree. Separate runtimes, no sanitizer throughput.
set -eu
top=${1:?pass an empty build root}
export ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1
for kind in debug address undefined; do
    flags=-g1
    if [ "$kind" != debug ]; then
        flags="$flags -fsanitize=$kind -fno-omit-frame-pointer -no-pie"
    fi
    dir="$top/$kind"
    cmake -S . -B "$dir" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS_DEBUG="$flags" -DTRADING_BUILD_BENCHMARKS=ON
    cmake --build "$dir" --target r6_bench r6_control -j4
    exe="$dir/benchmarks"
    "$exe/r6_bench" micro >/dev/null
    "$exe/r6_bench" K fixed 1000 100 700 42 32768 >/dev/null
    "$exe/r6_bench" G fixed 1000 100 700 >/dev/null
    "$exe/r6_bench" K max 100000 0 300 >/dev/null
    "$exe/r6_control" K fixed 1000 100 700 >/dev/null
    echo "$kind 5/5 passed"
done
