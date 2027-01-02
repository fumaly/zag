#!/usr/bin/env python3
"""Differential test: Stage 0 C parser vs Stage 1 Zag parser.

Both sides emit the same normalized record stream (see ast_ref.c and
compiler/selfhost/ast.zag):

    <AST dump: kind, flag, num, name, text, children..., end>
    lexdiag, kind, line, col, lexdiagend          (per lexer diagnostic)
    diag, kind, line, col, message, hint, diagend (per parser diagnostic)

For every input the byte streams must be identical. Errors are part of the
comparison: a syntax error must be reported at the same position with the
same message, and the recovered tree must have the same shape.
"""
import argparse
import os
import pathlib
import random
import subprocess
import sys
import tempfile

FUZZ_ALPHABET = (
    "abcdefghijklmnopqrstuvwxyz0123456789_"
    " \t\n{}()[];,:.+-*/%=!<>&|"
    '"\'\n'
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
    "examples/modules.zag",
    "tests/integration/defer_test.zag",
    "tests/integration/casts.zag",
    "tests/integration/modules_std.zag",
    "std/io/io.zag",
    "std/strings/strings.zag",
    "std/memory/memory.zag",
    # the Zag-written compiler sources: the largest real inputs in the tree
    "compiler/selfhost/ast.zag",
    "compiler/selfhost/lexer.zag",
    "compiler/selfhost/parser.zag",
]

EDGE_CASES = {
    "empty.zag": "",
    "comment_only.zag": "// nothing\n",
    "hello.zag": "fn main() -> i32 {\n    return 0;\n}\n",
    "no_main.zag": "struct S { a: i32 }\n",
    "missing_semi.zag": "fn main() -> i32 {\n    let x = 1\n    return x;\n}\n",
    "unclosed_paren.zag": "fn main() -> i32 {\n    print((1 + 2);\n    return 0;\n}\n",
    "unclosed_brace.zag": "fn main() -> i32 {\n    if true {\n        return 0;\n}\n",
    "bad_decl.zag": "fn main() -> i32 { return 0; }\n@\n",
    "expr_chain.zag": "fn main() -> i32 { return 1 + 2 * 3 - 4 / 2 % 3; }\n",
    "precedence.zag": "fn main() -> i32 { return 1 < 2 == 3 > 4 && !true || false; }\n",
    "nested_calls.zag": "fn main() -> i32 { print(len(\"abc\")); return 0; }\n",
    "struct_lit.zag": "struct P { x: i32, y: i32 }\nfn main() -> i32 {\n    let p = P { x: 1, y: 2 };\n    return p.x + p.y;\n}\n",
    "arrays.zag": "fn main() -> i32 {\n    let a = [1, 2, 3];\n    let b = [0; 4];\n    return a[0] + b[1];\n}\n",
    "slice.zag": "fn main() -> i32 {\n    let s = \"hello\";\n    let t = s[1..3];\n    return 0;\n}\n",
    "control.zag": "fn main() -> i32 {\n    for i in 0..10 {\n        while true { break; }\n        continue;\n    }\n    return 0;\n}\n",
    "defer_unsafe.zag": "fn main() -> i32 {\n    defer print(\"bye\");\n    unsafe { let p = alloc(i32, 4); free(p); }\n    return 0;\n}\n",
    "cast.zag": "fn main() -> i32 {\n    let a = 1;\n    let b = a as i64;\n    return b as i32;\n}\n",
    "imports.zag": "import io;\nimport strings;\nfn main() -> i32 { io.write(\"x\"); return 0; }\n",
    "extern_fn.zag": "extern fn foo(a: i32) -> i32;\nfn main() -> i32 { return foo(1); }\n",
    "deep_parens.zag": "fn main() -> i32 { return " + "(" * 60 + "1" + ")" * 60 + "; }\n",
    "deep_blocks.zag": "fn main() -> i32 {\n" + "{\n" * 40 + "}\n" * 40 + "    return 0;\n}\n",
    "long_chain.zag": "fn main() -> i32 { return " + " + ".join(str(i) for i in range(200)) + "; }\n",
    "block_comment_eof_line.zag": "fn x() {}\n/* never closed\n",
    "string_escape_newline.zag": '"a\\\nb"\n',
    "truncated_hex_escape.zag": '"\\x4',
    "garbage.zag": "fn fn fn ) ) )\n",
    "unterminated_string.zag": 'fn main() -> i32 { print("abc); return 0; }\n',
    "missing_ret.zag": "fn main() -> i32 {\n}\n",
    "unicode.zag": 'fn main() -> i32 { print("héllo"); return 0; }\n',
    "crlf.zag": "fn main() -> i32 {\r\n    return 0;\r\n}\r\n",
    "many_fns.zag": "".join(
        "fn f%d(a: i64) -> i64 { return a + %d; }\n" % (i, i) for i in range(40)
    ) + "fn main() -> i32 { return 0; }\n",
}


def run_ref(ref, path):
    return subprocess.run([ref, str(path)], capture_output=True)


def run_zag(driver, path):
    with open(path, "rb") as f:
        return subprocess.run([driver], stdin=f, capture_output=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zag", required=True, help="Stage 0 compiler binary")
    ap.add_argument("--ref", required=True, help="C AST reference binary")
    ap.add_argument("--src", required=True, help="repository root")
    ap.add_argument("--fuzz", type=int, default=40, help="random inputs to compare")
    ap.add_argument("--keep", default="", help="directory to keep mismatching inputs in")
    args = ap.parse_args()
    args.zag = os.path.abspath(args.zag)
    args.ref = os.path.abspath(args.ref)
    root = pathlib.Path(args.src).resolve()

    with tempfile.TemporaryDirectory() as td:
        td = pathlib.Path(td)
        driver = td / ("zparse.exe" if sys.platform.startswith("win") else "zparse")
        proc = subprocess.run(
            [args.zag, "build", str(root / "compiler/selfhost/parser_driver.zag"),
             "-o", str(driver)],
            capture_output=True, text=True, cwd=str(td))
        if proc.returncode != 0:
            print("failed to build Zag parser driver")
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
        rng = random.Random(0x5A60)
        for i in range(args.fuzz):
            n = rng.randrange(0, 200)
            text = "".join(rng.choice(FUZZ_ALPHABET) for _ in range(n))
            p = td / f"fuzz_{i:03d}.zag"
            p.write_bytes(text.encode("utf-8"))
            cases.append((p.name, p))

        failed = 0
        for name, path in cases:
            a = run_ref(args.ref, path)
            b = run_zag(driver, path)
            if a.returncode != 0:
                print(f"FAIL {name}: reference exited {a.returncode}: "
                      f"{a.stderr.decode(errors='replace')}")
                failed += 1
                continue
            if a.stdout != b.stdout:
                failed += 1
                print(f"FAIL {name}: AST/diagnostic stream differs")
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
                if args.keep:
                    d = pathlib.Path(args.keep)
                    d.mkdir(parents=True, exist_ok=True)
                    d.joinpath(pathlib.Path(name).name).write_bytes(path.read_bytes())
                    d.joinpath(pathlib.Path(name).name + ".ref").write_bytes(a.stdout)
                    d.joinpath(pathlib.Path(name).name + ".zag").write_bytes(b.stdout)
        total = len(cases)
        print(f"parser differential: {total - failed}/{total} inputs identical")
        return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
