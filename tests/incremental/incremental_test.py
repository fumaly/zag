#!/usr/bin/env python3
"""End-to-end tests for the v0.0.2 incremental cache and ownership checks.

Usage: incremental_test.py <path-to-zag> <project-root>
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ZAG = os.path.abspath(sys.argv[1])
ROOT = os.path.abspath(sys.argv[2])
FAILS = []


def check(cond, msg):
    if not cond:
        FAILS.append(msg)
        print("FAIL:", msg)
    else:
        print("ok:", msg)


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def run(args, cwd, extra_env=None):
    env = dict(os.environ)
    env["ZAG_RUNTIME_DIR"] = os.path.join(ROOT, "runtime")
    env["ZAG_STD_DIR"] = os.path.join(ROOT, "std")
    if extra_env:
        env.update(extra_env)
    p = subprocess.run([ZAG] + args, cwd=cwd, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    return p.returncode, p.stdout + p.stderr


def stats(text):
    d = {}
    m = re.search(r"manifest no-op hits: (\d+)", text)
    d["manifest"] = int(m.group(1)) if m else 0
    m = re.search(r"modules: (\d+) loaded, (\d+) parsed, (\d+) interface hits, (\d+) body hits, (\d+) body misses", text)
    if m:
        d.update(loaded=int(m.group(1)), parsed=int(m.group(2)),
                 iface_hits=int(m.group(3)), body_hits=int(m.group(4)),
                 body_misses=int(m.group(5)))
    m = re.search(r"invalidations: (\d+) \(own source changed (\d+), dependents of "
                  r"changed interfaces (\d+)\), rebuilt (\d+)", text)
    if m:
        d.update(invalidated=int(m.group(1)), invalidated_self=int(m.group(2)),
                 invalidated_deps=int(m.group(3)), rebuilt=int(m.group(4)))
    m = re.search(r"source bytes hashed: (\d+)", text)
    if m:
        d["hashed"] = int(m.group(1))
    m = re.search(r"cache: (\d+) lookups, (\d+) hits, (\d+) misses, (\d+) corrupt", text)
    if m:
        d.update(lookups=int(m.group(1)), cache_hits=int(m.group(2)),
                 cache_misses=int(m.group(3)), corrupt=int(m.group(4)))
    return d


def main():
    tmp = tempfile.mkdtemp(prefix="zag-inc-")
    try:
        proj = os.path.join(tmp, "p")
        write(os.path.join(proj, "util.zag"),
              "fn add(a: i64, b: i64) -> i64 {\n    return a + b;\n}\n")
        write(os.path.join(proj, "left.zag"),
              "fn left() -> i64 {\n    return 10;\n}\n")
        write(os.path.join(proj, "right.zag"),
              "fn right() -> i64 {\n    return 20;\n}\n")
        main_zag = os.path.join(proj, "main.zag")
        write(main_zag,
              "import util;\nimport left;\nimport right;\n\n"
              "fn main() -> i32 {\n"
              "    print(util.add(1, 2));\n"
              "    print(left.left());\n"
              "    print(right.right());\n"
              "    return 0;\n}\n")

        rc, out = run(["check", "--clear-cache", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "cold check succeeds")
        check(st.get("parsed", 0) >= 4, "cold check parses all modules")

        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "warm no-op check succeeds")
        check(st.get("manifest", 0) >= 1, "warm no-op uses the manifest fast path")
        check(st.get("parsed", 1) == 0, "warm no-op parses no modules")
        check(st.get("body_misses", 1) == 0, "warm no-op recomputes no bodies")
        check(st.get("invalidated", 1) == 0, "warm no-op invalidates nothing")
        check(st.get("rebuilt", 1) == 0, "warm no-op rebuilds no modules")

        # Local body edit: only util is invalidated.
        write(os.path.join(proj, "util.zag"),
              "fn add(a: i64, b: i64) -> i64 {\n    return a + b + 0;\n}\n")
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "body edit check succeeds")
        check(st.get("body_misses", 0) == 1, "body edit rechecks exactly one module")
        check(st.get("invalidated_self", 0) == 1,
              "body edit is reported as a self invalidation")
        check(st.get("invalidated_deps", 1) == 0,
              "body edit invalidates no dependents")
        check(st.get("rebuilt", 0) == 1, "body edit rebuilds one module")

        # Unrelated module edit: only right is invalidated.
        write(os.path.join(proj, "right.zag"),
              "fn right() -> i64 {\n    return 21;\n}\n")
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "unrelated edit check succeeds")
        check(st.get("body_misses", 0) == 1, "unrelated edit rechecks exactly one module")

        # Public interface change: util gains a function.
        write(os.path.join(proj, "util.zag"),
              "fn add(a: i64, b: i64) -> i64 {\n    return a + b;\n}\n\n"
              "fn mul(a: i64, b: i64) -> i64 {\n    return a * b;\n}\n")
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "interface change check succeeds")
        check(st.get("body_misses", 0) >= 1, "interface change invalidates the changed module")
        check(st.get("invalidated_deps", 0) >= 1,
              "interface change is reported as a dependent invalidation")
        check(st.get("invalidated", -1) ==
              st.get("invalidated_self", 0) + st.get("invalidated_deps", 0),
              "invalidation total is the sum of self and dependent invalidations")

        # Change a call site after the interface change.
        write(main_zag,
              "import util;\nimport left;\nimport right;\n\n"
              "fn main() -> i32 {\n"
              "    print(util.mul(2, 3));\n"
              "    print(left.left());\n"
              "    print(right.right());\n"
              "    return 0;\n}\n")
        rc, out = run(["check", "--stats", main_zag], proj)
        check(rc == 0, "changed call/import check succeeds")
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "warm check after interface change succeeds")
        check(st.get("manifest", 0) == 1,
              "interface-change check preserves the manifest fast path")
        check(st.get("parsed", 1) == 0,
              "warm check after interface change parses nothing")
        check(st.get("hashed", 1) == 0,
              "warm check after interface change hashes no source bytes")

        # Same-size edit with the old mtime restored. ctime still changes, so
        # the default metadata path must notice it; ZAG_STRICT_HASH must force
        # a content hash and notice it even if every timestamp were reused.
        right = os.path.join(proj, "right.zag")
        before = os.stat(right)
        with open(right, "r") as f:
            body = f.read()
        write(right, body.replace("return 21;", "return 22;"))
        os.utime(right, ns=(before.st_atime_ns, before.st_mtime_ns))
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "same-size edit with restored mtime succeeds")
        check(st.get("body_misses", 0) == 1,
              "same-size edit is detected without content rehashing")
        with open(right, "r") as f:
            body = f.read()
        before = os.stat(right)
        write(right, body.replace("return 22;", "return 23;"))
        os.utime(right, ns=(before.st_atime_ns, before.st_mtime_ns))
        rc, out = run(["check", "--stats", main_zag], proj,
                      {"ZAG_STRICT_HASH": "1"})
        st = stats(out)
        check(rc == 0, "strict-hash check succeeds")
        check(st.get("body_misses", 0) == 1,
              "ZAG_STRICT_HASH detects the edit by content")
        rc, out = run(["check", "--stats", main_zag], proj,
                      {"ZAG_STRICT_HASH": "1"})
        st = stats(out)
        check(rc == 0, "strict-hash warm check succeeds")
        check(st.get("parsed", 1) == 0, "strict-hash warm check parses nothing")

        # Corrupt one cache object; the compiler must recover by recomputing.
        cache = os.path.join(proj, ".zag-cache")
        objs = []
        for base, _, files in os.walk(cache):
            for f in files:
                objs.append(os.path.join(base, f))
        if objs:
            for obj in objs:
                with open(obj, "wb") as f:
                    f.write(b"not a zag cache object\n")
            rc, out = run(["check", "--stats", main_zag], proj)
            st = stats(out)
            check(rc == 0, "corrupted cache still checks successfully")
            check(st.get("corrupt", 0) >= 1 or st.get("parsed", 0) >= 1,
                  "corrupted cache is detected and recomputed")
        else:
            check(False, "cache directory contains objects")

        # A torn write (valid prefix, truncated tail) must be detected too.
        # Entries are written in place without a temporary file, so a short
        # file is the realistic crash artifact.
        rc, out = run(["check", "--stats", main_zag], proj)
        check(rc == 0, "cache rebuilt after corruption")
        objs = []
        for base, _, files in os.walk(cache):
            for f in files:
                objs.append(os.path.join(base, f))
        for obj in objs:
            with open(obj, "rb") as f:
                data = f.read()
            with open(obj, "wb") as f:
                f.write(data[: len(data) // 2])
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "truncated cache still checks successfully")
        check(st.get("corrupt", 0) >= 1 or st.get("parsed", 0) >= 1,
              "truncated cache entries are detected and recomputed")
        rc, out = run(["check", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "check succeeds after truncated entries are rewritten")
        check(st.get("manifest", 0) == 1,
              "rewritten entries restore the no-op manifest hit")

        # A cache-key change (ownership mode) must not reuse the other mode's entries.
        rc, out = run(["check", "--no-ownership", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "--no-ownership check succeeds")
        check(st.get("manifest", 0) == 0, "different cache key bypasses manifest hits")
        check(st.get("parsed", 0) >= 1, "different cache key reparses modules")

        # Version-style invalidation: clearing the cache forces a full parse.
        rc, out = run(["check", "--clear-cache", "--stats", main_zag], proj)
        st = stats(out)
        check(rc == 0, "clear-cache check succeeds")
        check(st.get("parsed", 0) >= 4, "clear-cache reparses all modules")

        # Import resolution is part of cache validity: a new standard-library
        # module can shadow a local import even though no cached source changed.
        std = os.path.join(tmp, "std")
        os.makedirs(std, exist_ok=True)
        shadow = os.path.join(tmp, "shadow")
        write(os.path.join(shadow, "shim.zag"),
              "fn value() -> i64 { return 1; }\n")
        shadow_main = os.path.join(shadow, "main.zag")
        write(shadow_main,
              "import shim;\nfn main() -> i32 {\n"
              "    print(shim.value());\n    return 0;\n}\n")
        env = {"ZAG_STD_DIR": std}
        rc, out = run(["check", "--clear-cache", shadow_main], shadow, env)
        check(rc == 0, "import shadow baseline check succeeds")
        rc, out = run(["check", shadow_main], shadow, env)
        check(rc == 0, "import shadow warm check succeeds")
        write(os.path.join(std, "shim", "shim.zag"),
              "fn other() -> i64 { return 2; }\n")
        rc, out = run(["check", shadow_main], shadow, env)
        check(rc != 0, "new std module invalidates a warm import resolution")
        check("value" in out, "shadowed import reports the missing function")
        os.remove(os.path.join(std, "shim", "shim.zag"))
        rc, out = run(["check", shadow_main], shadow, env)
        check(rc == 0, "removing the shadow restores the original resolution")

        # Ownership diagnostics.
        def expect_error(name, src, needle):
            d = os.path.join(tmp, name)
            os.makedirs(d, exist_ok=True)
            p = os.path.join(d, "main.zag")
            write(p, src)
            rc, out = run(["check", p], d)
            check(rc != 0, name + " is rejected")
            check(needle in out, name + " reports: " + needle)

        expect_error("uaf",
                     "fn main() -> i32 {\n"
                     "    let p = alloc(i32, 1);\n"
                     "    free(p);\n"
                     "    let x: i32 = *p;\n"
                     "    return 0;\n}\n",
                     "after it was freed")
        expect_error("dfree",
                     "fn main() -> i32 {\n"
                     "    let p = alloc(i32, 1);\n"
                     "    free(p);\n"
                     "    free(p);\n"
                     "    return 0;\n}\n",
                     "double free")
        expect_error("moved",
                     "fn main() -> i32 {\n"
                     "    let p = alloc(i32, 1);\n"
                     "    let q = p;\n"
                     "    free(p);\n"
                     "    free(q);\n"
                     "    return 0;\n}\n",
                     "moved")
        expect_error("retref",
                     "fn bad() -> *i32 {\n"
                     "    let x: i32 = 1;\n"
                     "    return &x;\n}\n"
                     "fn main() -> i32 { return 0; }\n",
                     "returning a reference")
        expect_error("borrow",
                     "fn take(a: *mut i32, b: *mut i32) -> i32 { return 0; }\n"
                     "fn main() -> i32 {\n"
                     "    mut x: i32 = 1;\n"
                     "    return take(&mut x, &mut x);\n}\n",
                     "already borrowed")
        d = os.path.join(tmp, "leak")
        os.makedirs(d, exist_ok=True)
        p = os.path.join(d, "main.zag")
        write(p,
              "fn main() -> i32 {\n"
              "    let p = alloc(i32, 1);\n"
              "    return 0;\n}\n")
        rc, out = run(["check", p], d)
        check(rc == 0, "leak is a warning, not a hard error")
        check("never freed" in out, "leak reports: never freed")
        # unsafe is the explicit escape hatch: UAF is allowed there.
        d = os.path.join(tmp, "unsafe_escape")
        os.makedirs(d, exist_ok=True)
        p = os.path.join(d, "main.zag")
        write(p,
              "fn main() -> i32 {\n"
              "    let p = alloc(i32, 1);\n"
              "    free(p);\n"
              "    unsafe { *p = 7; }\n"
              "    return 0;\n}\n")
        rc, out = run(["check", p], d)
        check(rc == 0, "unsafe block permits unchecked pointer use")

        # Native string correctness and growth.
        d = os.path.join(tmp, "strrun")
        os.makedirs(d, exist_ok=True)
        p = os.path.join(d, "main.zag")
        write(p,
              "fn main() -> i32 {\n"
              "    mut s: str = \"start\";\n"
              "    for i in 0..1000 {\n"
              "        s = s + \"x\";\n"
              "    }\n"
              "    print(len(s));\n"
              "    free(s);\n"
              "    return 0;\n}\n")
        rc, out = run(["build", "-O2", "-o", "prog", p], d)
        check(rc == 0, "string growth program builds")
        if rc == 0:
            r = subprocess.run([os.path.join(d, "prog")], stdout=subprocess.PIPE, text=True)
            check(r.returncode == 0 and r.stdout.strip() == "1005",
                  "string growth produces the expected length")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if FAILS:
        print("\n%d incremental/ownership test(s) failed" % len(FAILS))
        return 1
    print("\nall incremental/ownership tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
