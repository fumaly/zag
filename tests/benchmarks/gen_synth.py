#!/usr/bin/env python3
"""Generate a deterministic synthetic Zag project of approximately N lines.

The project is a chain of modules (mod0 -> mod1 -> ... -> modN-1); each module
imports the previous one and calls into it, so the dependency graph is real and
the last module is a transitive dependency of main.

Usage: gen_synth.py <out-dir> <target-lines> [--functions-per-module K]
"""
import argparse
import os
import sys

FUNC_LINES = 9  # lines per generated function (including braces)


def gen_module(idx: int, nfuncs: int, prev: int | None) -> str:
    out = []
    if prev is not None:
        out.append(f"import mod{prev};")
    for f in range(nfuncs):
        # Half the functions call the previous module (a real cross-module
        # dependency); the rest are local arithmetic.
        if prev is not None and (f % 2 == 0):
            out.append(f"fn f{f}(a: i64) -> i64 {{")
            out.append(f"    let b: i64 = mod{prev}.f0(a + {f});")
            out.append(f"    let c: i64 = b * 3;")
            out.append(f"    if c > 10 {{")
            out.append(f"        return c;")
            out.append(f"    }}")
            out.append(f"    return c - {idx + f + 1};")
            out.append(f"}}")
        else:
            out.append(f"fn f{f}(a: i64) -> i64 {{")
            out.append(f"    let b: i64 = a * {f + 3};")
            out.append(f"    let c: i64 = b + {idx + 7};")
            out.append(f"    if c > 10 {{")
            out.append(f"        return c;")
            out.append(f"    }}")
            out.append(f"    return c - 1;")
            out.append(f"}}")
    return "\n".join(out) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir")
    ap.add_argument("target_lines", type=int)
    ap.add_argument("--functions-per-module", type=int, default=40)
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    nfuncs = args.functions_per_module
    per_module = nfuncs * FUNC_LINES + 2
    nmods = max(1, (args.target_lines - 10) // per_module)

    lines = 0
    for m in range(nmods):
        text = gen_module(m, nfuncs, m - 1 if m > 0 else None)
        with open(os.path.join(args.out_dir, f"mod{m}.zag"), "w") as fh:
            fh.write(text)
        lines += text.count("\n")

    main_src = (
        f"import mod{nmods - 1};\n"
        "fn main() -> i32 {\n"
        f"    let r: i64 = mod{nmods - 1}.f0(1);\n"
        "    print(r);\n"
        "    return 0;\n"
        "}\n"
    )
    with open(os.path.join(args.out_dir, "main.zag"), "w") as fh:
        fh.write(main_src)
    lines += main_src.count("\n")

    print(f"synthetic project: {nmods} modules, {nmods * nfuncs} functions, "
          f"{lines} lines in {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
