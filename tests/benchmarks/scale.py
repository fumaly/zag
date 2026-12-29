#!/usr/bin/env python3
"""Measure cold and warm `zag check` scaling on generated projects.

Usage: scale.py <path-to-zag> [--quick]

Projects are generated under /tmp/zag-scale-<label>. Existing directories are
reused, so the cache state is whatever the last run left. Each cold run starts
with --clear-cache.
"""
import os
import statistics
import subprocess
import sys
import time

ZAG = os.path.abspath(sys.argv[1])
HERE = os.path.dirname(os.path.abspath(__file__))
QUICK = "--quick" in sys.argv

CASES = [
    ("1k", 1000, 40),
    ("10k", 10000, 40),
    ("100k", 100000, 40),
    ("1m", 1000000, 40),
    ("3.6m", 4060000, 40),
]
if not QUICK:
    CASES.append(("3.6m-wide", 4060000, 200))


def timed(args, cwd):
    start = time.perf_counter()
    p = subprocess.Popen(args, cwd=cwd, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    return (time.perf_counter() - start) * 1000.0, ru.ru_maxrss // 1024, status


def main():
    print(f"{'project':12} {'files':>6} {'cold_ms':>9} {'cold_MB':>8} "
          f"{'warm_ms':>9} {'warm_MB':>8}")
    for label, lines, per_mod in CASES:
        d = f"/tmp/zag-scale-{label}"
        main_zag = os.path.join(d, "main.zag")
        if not os.path.exists(main_zag):
            subprocess.run([sys.executable, os.path.join(HERE, "gen_synth.py"),
                            d, str(lines), "--functions-per-module", str(per_mod)],
                           check=True, stdout=subprocess.DEVNULL)
        cold = timed([ZAG, "check", "--clear-cache", main_zag], d)
        warm = [timed([ZAG, "check", main_zag], d) for _ in range(3)]
        files = len([f for f in os.listdir(d) if f.startswith("mod")])
        print(f"{label:12} {files:6d} {cold[0]:9.1f} {cold[1]:8d} "
              f"{statistics.median(x[0] for x in warm):9.1f} {warm[0][1]:8d}")
        if cold[2] != 0 or any(x[2] != 0 for x in warm):
            print("  warning: a check returned non-zero")


if __name__ == "__main__":
    main()
