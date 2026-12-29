#!/bin/bash
# Benchmark runner: compares Zag (compiled with the given opt level) against C
# compiled with the same gcc optimization level. Usage: ./run.sh [O-level]
OPT=${1:-2}
ZAG=../../build/dev/zag
GCC=gcc
RESULTS=""
# one helper: run 3 times, report the best (lowest) wall time in ms
best_of_3() {
    local bin=$1
    local best=999999
    for i in 1 2 3; do
        local start=$(date +%s%N)
        ./$bin > /dev/null 2>&1
        local end=$(date +%s%N)
        local ms=$(( (end - start) / 1000000 ))
        [ $ms -lt $best ] && best=$ms
    done
    echo $best
}

echo "Zag v0.0.1 benchmarks (best of 3, ms) -O$OPT"
printf "%-12s %10s %10s\n" "workload" "C" "Zag"
for name in int_arith float_arith fib calls arrays strings alloc; do
    $GCC -O$OPT -o $name.bin $name.c -lm
    $ZAG build -O$OPT -o $name.zout $name.zag 2>/dev/null || { printf "%-12s (zag build failed)\n" $name; continue; }
    cb=$(best_of_3 $name.bin)
    zb=$(best_of_3 $name.zout)
    printf "%-12s %10s %10s\n" "$name" "$cb" "$zb"
done
