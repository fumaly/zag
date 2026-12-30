#!/usr/bin/env python3
"""Measure cold and warm `zag check` scaling on generated projects.

Usage: scale.py <path-to-zag> [--quick]

Projects are generated under /tmp/zag-scale-<label>. Existing directories are
reused, so the cache state is whatever the last run left. Each cold run starts
with --clear-cache.

Every number is the minimum of REPEATS runs. Minimum, not mean: the machine
may host unrelated load, which can only make a run slower, so the fastest run
is the closest estimate of the work the compiler actually does. Peak RSS is
reported from the fastest cold run and the fastest warm run.
"""
import os
import subprocess
import sys
import time

ZAG = os.path.abspath(sys.argv[1])
HERE = os.path.dirname(os.path.abspath(__file__))
QUICK = "--quick" in sys.argv
REPEATS = 1 if QUICK else 3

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


def edit_one_function(path):
    """Change the body of mod0.f0 without touching its signature."""
    with open(path, "rb") as fh:
        original = fh.read()
    edited = original.replace(b"a * 3;", b"a * 4;", 1)
    if edited == original:
        return None
    with open(path, "wb") as fh:
        fh.write(edited)
    return original


def main():
    print(f"{'project':12} {'files':>6} {'cold_ms':>9} {'cold_MB':>8} "
          f"{'warm_ms':>9} {'warm_MB':>8} {'edit_ms':>8}")
    for label, lines, per_mod in CASES:
        d = f"/tmp/zag-scale-{label}"
        main_zag = os.path.join(d, "main.zag")
        if not os.path.exists(main_zag):
            subprocess.run([sys.executable, os.path.join(HERE, "gen_synth.py"),
                            d, str(lines), "--functions-per-module", str(per_mod)],
                           check=True, stdout=subprocess.DEVNULL)
        cold = [timed([ZAG, "check", "--clear-cache", main_zag], d)
                for _ in range(REPEATS)]
        warm = [timed([ZAG, "check", main_zag], d) for _ in range(REPEATS + 2)]
        best_cold = min(cold, key=lambda x: x[0])
        best_warm = min(warm, key=lambda x: x[0])
        files = len([f for f in os.listdir(d) if f.startswith("mod")])
        # Local edit: change one function body in the deepest module, which is
        # the worst case for interface restoration, then restore the file.
        edit = float("nan")
        mod0 = os.path.join(d, "mod0.zag")
        if REPEATS > 1 and os.path.exists(mod0):
            runs = []
            for _ in range(2):
                original = edit_one_function(mod0)
                if original is None:
                    break
                runs.append(timed([ZAG, "check", main_zag], d))
                with open(mod0, "wb") as fh:
                    fh.write(original)
            if runs:
                edit = min(x[0] for x in runs)
        print(f"{label:12} {files:6d} {best_cold[0]:9.1f} {best_cold[1]:8d} "
              f"{best_warm[0]:9.1f} {best_warm[1]:8d} {edit:8.1f}")
        if best_cold[2] != 0 or any(x[2] != 0 for x in warm + cold):
            print("  warning: a check returned non-zero")


if __name__ == "__main__":
    main()
