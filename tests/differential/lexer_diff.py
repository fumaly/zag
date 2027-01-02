#!/usr/bin/env python3
"""Differential test: Stage 0 C lexer vs Stage 1 Zag lexer.

Both sides emit one record per token/diagnostic:
    kind(or 100+diag_code), line, col, text_len, text
For every input the byte streams must be identical.
"""
import argparse
import os
import pathlib
import random
import subprocess
import sys
import tempfile

FUZZ_ALPHABET = (
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"
    " \t\n\r{}()[];,:.+-*/%=!<>&|^~\"'\\#@$?"
)

CORPUS = [
    "examples/hello.zag",
    "examples/variables.zag",
    "examples/functions.zag",
    "examples/control_flow.zag",
    "examples/structs.zag",
    "examples/arrays.zag",
    "examples/memory.zag",
    "examples/strings.zag",
    "tests/integration/defer_test.zag",
    "tests/integration/casts.zag",
    "tests/integration/modules_std.zag",
    "std/io/io.zag",
    "std/strings/strings.zag",
    "std/memory/memory.zag",
    "compiler/selfhost/lexer.zag",
    "compiler/selfhost/lexer_driver.zag",
]

EDGE_CASES = {
    "empty.zag": "",
    "whitespace.zag": " \t\r\n\v\f  // line\n/* block */\n",
    "keywords.zag": "fn let mut struct return if else while for in break continue defer unsafe import as extern true false\n",
    "ops.zag": "(){}[] ,;: -> .. & + - * / % = == != < > <= >= && || ! | ^ ~ << >> += -= *= /= %=\n",
    "numbers.zag": "0 42 1_000 0xFF 0b1010 0o17 1.5 2e5 2.5e-3 .5 0x 0b\n",
    "strings.zag": '"a" "a\\n\\t\\r\\0\\\\\\"\\\'" "\\x41" "bad\\q" "\\x0"\n',
    "unterminated.zag": '"abc',
    "newline_string.zag": '"abc\nfn',
    "block_comment.zag": "/* never closed",
    "block_comment_eof_line.zag": "fn x() {}\n/* never closed\n",
    "string_escape_newline.zag": '"a\\\nb"\n',
    "truncated_hex_escape.zag": '"\\x4',
    "invalid.zag": "fn @ § x\n",
    "crlf.zag": "fn main() -> i32 {\r\n    return 0;\r\n}\r\n",
    "deep_comment.zag": "// one\n/* two\n three */ fn x() {}\n",
    "adjacent.zag": "a+b*c==d&&e||!f<<2>>1",
    "long_ident.zag": "a" * 200 + " = 1;\n",
    "unicode_string.zag": '"héllo" // héllo\nfn',
    "many_tokens.zag": "fn f0(a: i64) -> i64 { let b = a * 3; return b + 7; }\n" * 200,
}


def run_ref(ref, path):
    return subprocess.run([ref, str(path)], capture_output=True)


def run_zag(driver, path):
    with open(path, "rb") as f:
        return subprocess.run([driver], stdin=f, capture_output=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zag", required=True, help="Stage 0 compiler binary")
    ap.add_argument("--ref", required=True, help="C lexer reference binary")
    ap.add_argument("--src", required=True, help="repository root")
    ap.add_argument("--fuzz", type=int, default=60, help="random inputs to compare")
    args = ap.parse_args()
    args.zag = os.path.abspath(args.zag)
    args.ref = os.path.abspath(args.ref)
    root = pathlib.Path(args.src).resolve()

    with tempfile.TemporaryDirectory() as td:
        td = pathlib.Path(td)
        driver = td / ("zlexer.exe" if sys.platform.startswith("win") else "zlexer")
        proc = subprocess.run(
            [args.zag, "build", str(root / "compiler/selfhost/lexer_driver.zag"),
             "-o", str(driver)],
            capture_output=True, text=True, cwd=str(td))
        if proc.returncode != 0:
            print("failed to build Zag lexer driver")
            print(proc.stdout)
            print(proc.stderr)
            return 1

        cases = []
        for rel in CORPUS:
            p = root / rel
            if p.exists():
                cases.append((rel, p))
        for name, text in EDGE_CASES.items():
            p = td / name
            p.write_bytes(text.encode("utf-8"))
            cases.append((name, p))
        rng = random.Random(0x5A6)
        for i in range(args.fuzz):
            n = rng.randrange(0, 300)
            text = "".join(rng.choice(FUZZ_ALPHABET) for _ in range(n))
            if i % 7 == 0:
                text += "\u00e9"
            p = td / f"fuzz_{i:03d}.zag"
            p.write_bytes(text.encode("utf-8"))
            cases.append((p.name, p))

        failed = 0
        for name, path in cases:
            a = run_ref(args.ref, path)
            b = run_zag(driver, path)
            if a.returncode != 0:
                print(f"FAIL {name}: reference exited {a.returncode}: {a.stderr.decode(errors='replace')}")
                failed += 1
                continue
            if a.stdout != b.stdout:
                failed += 1
                print(f"FAIL {name}: token/diagnostic stream differs")
                al = a.stdout.splitlines()
                bl = b.stdout.splitlines()
                for i, (x, y) in enumerate(zip(al, bl)):
                    if x != y:
                        print(f"  first difference at line {i + 1}:")
                        print(f"    C  : {x!r}")
                        print(f"    Zag: {y!r}")
                        break
                else:
                    print(f"  C lines={len(al)} Zag lines={len(bl)}")
        total = len(cases)
        print(f"lexer differential: {total - failed}/{total} inputs identical")
        return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
