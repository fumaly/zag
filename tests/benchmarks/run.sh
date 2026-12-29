#!/bin/bash
# Benchmark runner: compares Zag against C at the same optimization level.
# Usage: ./run.sh [O-level]
OPT=${1:-2}
ZAG=${ZAG:-../../build/zag}
GCC=${GCC:-gcc}

median_of_5() {
    local bin=$1
    local times=()
    for i in 1 2 3 4 5; do
        local start=$(date +%s%N)
        ./$bin > /dev/null 2>&1
        local end=$(date +%s%N)
        times+=( $(( (end - start) / 1000000 )) )
    done
    printf '%s\n' "${times[@]}" | sort -n | sed -n '3p'
}

echo "Zag v0.0.2 benchmarks (median of 5, ms) -O$OPT"
printf "%-12s %10s %10s\n" "workload" "C" "Zag"
for name in int_arith float_arith fib calls arrays strings alloc; do
    $GCC -O$OPT -o $name.cbin $name.c -lm || { printf "%-12s (C build failed)\n" $name; continue; }
    $ZAG build -O$OPT -o $name.zbin $name.zag 2>/dev/null || { printf "%-12s (Zag build failed)\n" $name; continue; }
    cb=$(median_of_5 $name.cbin)
    zb=$(median_of_5 $name.zbin)
    printf "%-12s %10s %10s\n" "$name" "$cb" "$zb"
done
