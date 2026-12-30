#!/usr/bin/env python3
"""Validate the Zag agent skill against the real compiler.

Checks, in order:

1. SKILL.md has valid frontmatter: `name`, `description` within the specification
   limits, and `name` equal to the skill directory name.
2. Every file referenced from SKILL.md (relative paths) exists.
3. Every directory in examples/ compiles with `zag build` and runs with the
   expected output (expected.txt) or the expected diagnostic (expected_error.txt).
4. Every ```zag block in SKILL.md and references/*.md either appears verbatim in
   an example file or compiles on its own (fragments that are not complete
   programs are collected in `snippets` and compiled together with a wrapper).
5. Language facts that are easy to break are re-checked against the compiler:
   unsupported syntax must be rejected, documented syntax must be accepted.

Usage: validate.py [--zag PATH] [--keep]

Exit status is 0 when every check passes. Each failure is printed with the
check name so it can be fixed directly.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SKILL = os.path.join(HERE, "SKILL.md")
REFS = os.path.join(HERE, "references")
EXAMPLES = os.path.join(HERE, "examples")

failures = []
passes = 0


def check(name, ok, detail=""):
    global passes
    if ok:
        passes += 1
        print(f"PASS  {name}")
    else:
        failures.append(name)
        print(f"FAIL  {name}")
        if detail:
            for line in detail.strip().splitlines():
                print(f"      {line}")


def run(cmd, cwd=None, timeout=120):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                          timeout=timeout)


# ----------------------------------------------------------------------
# 1. frontmatter
# ----------------------------------------------------------------------

def parse_frontmatter(text):
    if not text.startswith("---\n"):
        return None, text
    end = text.find("\n---\n", 3)
    if end < 0:
        return None, text
    raw = text[4:end]
    body = text[end + 5:]
    fields = {}
    key = None
    for line in raw.splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if line[0] not in " \t":
            if ":" not in line:
                return None, text
            key, _, value = line.partition(":")
            key = key.strip()
            fields[key] = value.strip()
        elif key:
            fields[key] += " " + line.strip()
    return fields, body


def check_frontmatter():
    text = open(SKILL).read()
    fields, body = parse_frontmatter(text)
    check("frontmatter parses", fields is not None)
    if not fields:
        return
    name = fields.get("name", "").strip('"')
    desc = fields.get("description", "").strip('"')
    check("name is 'zag'", name == "zag", f"got {name!r}")
    check("name matches directory",
          os.path.basename(HERE) == "zag", f"directory is {HERE}")
    check("name charset", bool(re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", name)),
          f"got {name!r}")
    check("description present", len(desc) > 0)
    check("description <= 1024 chars", len(desc) <= 1024,
          f"length {len(desc)}")
    check("description mentions zag", "zag" in desc.lower())
    for verb in ("write", "debug", "compile"):
        check(f"description mentions '{verb}'", verb in desc.lower())
    compat = fields.get("compatibility", "")
    if compat:
        check("compatibility <= 500 chars", len(compat) <= 500,
              f"length {len(compat)}")
    check("SKILL.md body under 500 lines", body.count("\n") < 500,
          f"{body.count(chr(10))} lines")
    check("SKILL.md has no unresolved placeholders",
          "TODO" not in body and "FIXME" not in body)


def check_references():
    text = open(SKILL).read()
    links = re.findall(r"\]\(([^)#]+)\)", text)
    for link in sorted(set(links)):
        if link.startswith("http"):
            continue
        path = os.path.normpath(os.path.join(HERE, link))
        check(f"reference exists: {link}", os.path.isfile(path))
    for name in os.listdir(REFS):
        check(f"reference referenced from SKILL.md: {name}",
              name in text, f"references/{name} is not linked")
    check("no references deeper than one level",
          all(os.path.isfile(os.path.join(REFS, n)) for n in os.listdir(REFS)))


# ----------------------------------------------------------------------
# 3. examples
# ----------------------------------------------------------------------

def check_examples(zag):
    for name in sorted(os.listdir(EXAMPLES)):
        d = os.path.join(EXAMPLES, name)
        if not os.path.isdir(d):
            continue
        work = tempfile.mkdtemp(prefix="zagskill-")
        try:
            for f in os.listdir(d):
                if os.path.isfile(os.path.join(d, f)):
                    shutil.copy(os.path.join(d, f), work)
            err_path = os.path.join(d, "expected_error.txt")
            out_path = os.path.join(d, "expected.txt")
            build = run([zag, "build", "-o", "prog", "main.zag"], cwd=work)
            if os.path.exists(err_path):
                want = open(err_path).read().strip()
                got = (build.stderr + build.stdout).strip()
                check(f"example {name}: rejected as documented",
                      build.returncode != 0 and want in got,
                      f"expected error containing:\n{want}\n--- got ---\n{got}")
                continue
            check(f"example {name}: compiles", build.returncode == 0,
                  build.stderr + build.stdout)
            if build.returncode != 0:
                continue
            prog = run([os.path.join(work, "prog")], cwd=work)
            want = open(out_path).read() if os.path.exists(out_path) else ""
            check(f"example {name}: output matches", prog.stdout == want,
                  f"--- expected ---\n{want}--- got ---\n{prog.stdout}")
            check(f"example {name}: exit status 0", prog.returncode == 0,
                  f"status {prog.returncode}")
        finally:
            shutil.rmtree(work, ignore_errors=True)


# ----------------------------------------------------------------------
# 4. code blocks in the docs
# ----------------------------------------------------------------------

def extract_zag_blocks(path):
    text = open(path).read()
    return re.findall(r"```zag\n(.*?)```", text, re.S)


def check_blocks(zag):
    programs = {}
    for name in os.listdir(EXAMPLES):
        d = os.path.join(EXAMPLES, name)
        if os.path.isdir(d):
            for f in os.listdir(d):
                if f.endswith(".zag"):
                    programs[open(os.path.join(d, f)).read().strip()] = name

    fixtures = os.path.join(EXAMPLES, "modules")
    docs = [SKILL] + [os.path.join(REFS, n) for n in sorted(os.listdir(REFS))]
    for doc in docs:
        for i, block in enumerate(extract_zag_blocks(doc)):
            src = block.strip()
            label = f"{os.path.relpath(doc, HERE)} block {i + 1}"
            if src in programs:
                check(f"block matches example: {label}", True)
                continue
            first = next((l for l in src.splitlines()
                          if l.strip() and not l.strip().startswith("//")), "")
            decls = first.startswith(("fn ", "struct ", "import ", "extern "))
            work = tempfile.mkdtemp(prefix="zagblock-")
            try:
                for f in os.listdir(fixtures):
                    if f.endswith(".zag") and f != "main.zag":
                        shutil.copy(os.path.join(fixtures, f), work)
                if decls:
                    body = src
                    if "fn main(" not in body:
                        body += "\nfn main() -> i32 {\n    return 0;\n}\n"
                else:
                    body = "fn main() -> i32 {\n" + src + "\n    return 0;\n}\n"
                open(os.path.join(work, "main.zag"), "w").write(body)
                res = run([zag, "check", "helper_check_pre.zag"], cwd=work) \
                    if False else run([zag, "check", "main.zag"], cwd=work)
                check(f"block compiles: {label}", res.returncode == 0,
                      res.stdout + res.stderr)
            finally:
                shutil.rmtree(work, ignore_errors=True)


# ----------------------------------------------------------------------
# 5. behavioural facts
# ----------------------------------------------------------------------

ACCEPT = {
    "mut binding and compound assignment":
        "fn main() -> i32 {\n    mut x: i32 = 1;\n    x += 2;\n    return 0;\n}\n",
    "let mut spelling":
        "fn main() -> i32 {\n    let mut x: i64 = 1;\n    x = 2;\n    return 0;\n}\n",
    "for over range":
        "fn main() -> i32 {\n    for i in 0..3 {\n        print(i);\n    }\n    return 0;\n}\n",
    "void function":
        "fn log(s: str) {\n    print(s);\n}\nfn main() -> i32 {\n    log(\"x\");\n    return 0;\n}\n",
    "defer free":
        "fn main() -> i32 {\n    let p = alloc(u8, 4);\n    defer free(p);\n    return 0;\n}\n",
    "unsafe pointer write":
        "fn main() -> i32 {\n    mut v: i32 = 0;\n    let p: *mut i32 = &mut v;\n    unsafe { *p = 1; }\n    return 0;\n}\n",
    "struct literal in let initializer":
        "struct P { x: i32 }\nfn main() -> i32 {\n    let p = P { x: 1 };\n    print(p.x);\n    return 0;\n}\n",
    "struct literal as call argument":
        "struct P { x: i32 }\nfn take(p: P) -> i32 { return p.x; }\nfn main() -> i32 {\n    print(take(P { x: 5 }));\n    return 0;\n}\n",
    "str concatenation and comparison":
        "fn main() -> i32 {\n    let s = \"a\" + \"b\";\n    if s == \"ab\" { print(s); }\n    free(s);\n    return 0;\n}\n",
    "slice":
        "fn main() -> i32 {\n    let s = \"abcdef\";\n    print(s[1..3]);\n    return 0;\n}\n",
    "cast between numerics":
        "fn main() -> i32 {\n    let a: i32 = 3;\n    let b: u8 = a as u8;\n    let c: f64 = b as f64;\n    print(c);\n    return 0;\n}\n",
    "std modules":
        "import math;\nimport strings;\nimport memory;\nimport platform;\nfn main() -> i32 {\n    print(math.sqrt(4.0));\n    print(strings.eq(\"a\", \"a\"));\n    print(memory.size_of(str));\n    print(platform.os());\n    return 0;\n}\n",
    "module function and struct":
        None,  # covered by examples/modules
    "repeat array literal":
        "fn main() -> i32 {\n    let a: [i32; 4] = [7; 4];\n    print(a[3]);\n    return 0;\n}\n",
}

REJECT = {
    "implicit numeric conversion":
        "fn main() -> i32 {\n    let a: i32 = 1;\n    let b: i64 = a;\n    return 0;\n}\n",
    "integer condition":
        "fn main() -> i32 {\n    if 1 { print(\"x\"); }\n    return 0;\n}\n",
    "struct literal in if condition":
        "struct P { x: i32 }\nfn main() -> i32 {\n    if (P { x: 1 }).x > 0 { print(1); }\n    return 0;\n}\n",
    "deref outside unsafe":
        "fn main() -> i32 {\n    mut v: i32 = 0;\n    let p: *mut i32 = &mut v;\n    *p = 1;\n    return 0;\n}\n",
    "double free":
        "fn main() -> i32 {\n    let p = alloc(u8, 8);\n    free(p);\n    free(p);\n    return 0;\n}\n",
    "missing return":
        "fn f(x: i32) -> i32 {\n    if x > 0 { return 1; }\n}\nfn main() -> i32 { return f(1); }\n",
    "str + int":
        "fn main() -> i32 {\n    let s = \"a\" + 1;\n    return 0;\n}\n",
    "extern fn in user code":
        "extern fn puts(s: str) -> i32;\nfn main() -> i32 { return 0; }\n",
    "generics":
        "fn id<T>(x: T) -> T { return x; }\nfn main() -> i32 { return 0; }\n",
    "top-level statement":
        "print(\"x\");\nfn main() -> i32 { return 0; }\n",
    "main with parameters":
        "fn main(argc: i32) -> i32 { return 0; }\n",
}


def check_facts(zag):
    work = tempfile.mkdtemp(prefix="zagfacts-")
    try:
        for name, src in ACCEPT.items():
            if src is None:
                continue
            open(os.path.join(work, "main.zag"), "w").write(src)
            res = run([zag, "check", "main.zag"], cwd=work)
            check(f"accepts {name}", res.returncode == 0,
                  res.stdout + res.stderr)
        for name, src in REJECT.items():
            open(os.path.join(work, "main.zag"), "w").write(src)
            res = run([zag, "check", "main.zag"], cwd=work)
            check(f"rejects {name}", res.returncode != 0,
                  "compiler accepted it:\n" + src)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zag", default=os.environ.get(
        "ZAG", os.path.join(os.path.dirname(HERE), "..", "build", "zag")))
    args = ap.parse_args()
    zag = os.path.abspath(args.zag)
    if not os.access(zag, os.X_OK):
        print(f"zag compiler not found at {zag}; pass --zag PATH", file=sys.stderr)
        return 2

    ver = run([zag, "version"])
    print(f"compiler: {ver.stdout.strip() or ver.stderr.strip()}")
    check("compiler runs", ver.returncode == 0)

    check_frontmatter()
    check_references()
    check_examples(zag)
    check_blocks(zag)
    check_facts(zag)

    print()
    print(f"{passes} checks passed, {len(failures)} failed")
    if failures:
        for name in failures:
            print(f"  failed: {name}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
