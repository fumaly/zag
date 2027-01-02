#!/usr/bin/env python3
"""Cheap regression guard for compiler speed and memory.

Thresholds are deliberately loose: this catches order-of-magnitude or
algorithmic regressions on slow CI machines, not small benchmark noise.
"""
import argparse
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import time

GEN = pathlib.Path(__file__).with_name("gen_synth.py")


def timed_rss(zag, cwd, args):
    start = time.perf_counter()
    p = subprocess.Popen([zag] + args, cwd=cwd, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    # Linux reports ru_maxrss in KiB; macOS reports bytes.
    rss_kb = ru.ru_maxrss // 1024 if sys.platform == "darwin" else ru.ru_maxrss
    return (time.perf_counter() - start) * 1000.0, rss_kb // 1024, status


def main():
    if not hasattr(os, "wait4"):
        print("perf guard skipped: peak RSS measurement needs os.wait4")
        return 0
    ap = argparse.ArgumentParser()
    ap.add_argument("--zag", required=True)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as td:
        proj = pathlib.Path(td) / "perf"
        subprocess.run([sys.executable, str(GEN), str(proj), "100000",
                        "--functions-per-module", "40"],
                       check=True, stdout=subprocess.DEVNULL)
        main_zag = str(proj / "main.zag")
        cold_ms, cold_mb, rc = timed_rss(args.zag, str(proj),
                                         ["check", "--clear-cache", main_zag])
        if rc != 0:
            print(f"FAIL cold check exited {rc}")
            return 1
        warm_ms, warm_mb, rc = timed_rss(args.zag, str(proj), ["check", main_zag])
        if rc != 0:
            print(f"FAIL warm check exited {rc}")
            return 1
        stats = subprocess.run([args.zag, "check", "--stats", main_zag],
                               cwd=str(proj), capture_output=True, text=True)
        m = re.search(r"modules: (\d+) loaded, (\d+) parsed", stats.stdout)
        if stats.returncode != 0 or not m:
            print("FAIL could not read --stats output")
            return 1
        parsed = int(m.group(2))
        # The default is the two-phase parse; --fast-memory keeps every body in
        # memory and is the high-water mark the default must stay under.
        fast_ms, fast_mb, rc = timed_rss(
            args.zag, str(proj),
            ["check", "--clear-cache", "--fast-memory", main_zag])
        if rc != 0:
            print(f"FAIL --fast-memory exited {rc}")
            return 1

        problems = []
        if cold_ms > 20000:
            problems.append(f"cold check {cold_ms:.0f} ms exceeds 20 s")
        if warm_ms > max(500.0, cold_ms * 0.5):
            problems.append(f"warm check {warm_ms:.0f} ms is not clearly "
                            f"cheaper than cold {cold_ms:.0f} ms")
        if parsed != 0:
            problems.append(f"warm no-op parsed {parsed} modules (expected 0)")
        if cold_mb > 1024:
            problems.append(f"cold peak RSS {cold_mb} MB exceeds 1 GiB")
        if warm_mb > 256:
            problems.append(f"warm peak RSS {warm_mb} MB exceeds 256 MiB")
        # Sanitizers add allocator overhead/quarantine; allow a small margin so
        # the guard still catches a real reversal without failing ASan builds.
        if cold_mb > fast_mb + 64:
            problems.append(f"default RSS {cold_mb} MB exceeds --fast-memory "
                            f"{fast_mb} MB + 64: two-phase parsing regressed")

        print(f"perf guard: cold {cold_ms:.0f} ms / {cold_mb} MB, "
              f"warm {warm_ms:.1f} ms / {warm_mb} MB (parsed {parsed}), "
              f"fast-memory {fast_ms:.0f} ms / {fast_mb} MB")
        for p in problems:
            print("FAIL " + p)
        return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())
