#!/usr/bin/env python3
"""Check repository documentation for broken links and stale references.

Fails when:
  * a relative Markdown link points at a file that does not exist;
  * a link points at a file outside the repository;
  * a document references a removed page;
  * the version string does not match the CMake project version.

Usage: check_links.py <repo-root>
"""
import os
import re
import sys

LINK = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
REMOVED = [
    "docs/BENCHMARKS.md", "docs/CACHE.md", "docs/COMPILER_ARCHITECTURE.md",
    "docs/CROSS_COMPILATION.md", "docs/GETTING_STARTED.md", "docs/INCREMENTAL.md",
    "docs/LANGUAGE_SPEC.md", "docs/LLVM_BACKEND.md", "docs/MEMORY_MODEL.md",
    "docs/MEMORY_SAFETY.md",
]
SKIP_DIRS = {"build", ".git", ".zag-cache", "third_party", "node_modules"}


def markdown_files(root):
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames
                       if d not in SKIP_DIRS and not d.startswith(".cache")]
        for name in filenames:
            if name.endswith(".md"):
                yield os.path.join(dirpath, name)


def main():
    root = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
    problems = []
    checked = 0
    for path in sorted(markdown_files(root)):
        text = open(path, encoding="utf-8", errors="replace").read()
        rel = os.path.relpath(path, root)
        for target in LINK.findall(text):
            target = target.split("#", 1)[0].strip()
            if not target or target.startswith(("http://", "https://", "mailto:")):
                continue
            checked += 1
            resolved = os.path.normpath(os.path.join(os.path.dirname(path), target))
            if not os.path.exists(resolved):
                problems.append(f"{rel}: broken link -> {target}")
            elif not os.path.abspath(resolved).startswith(root + os.sep):
                problems.append(f"{rel}: link leaves the repository -> {target}")

    for path in markdown_files(root):
        rel = os.path.relpath(path, root)
        if rel == "CHANGELOG.md":
            continue  # release history keeps the names it shipped with
        text = open(path, encoding="utf-8", errors="replace").read()
        for gone in REMOVED:
            if gone in text:
                problems.append(f"{rel}: references removed page {gone}")

    cmake = open(os.path.join(root, "CMakeLists.txt")).read()
    version = re.search(r'set\(ZAG_VERSION "([0-9.]+)"\)', cmake)
    if not version:
        problems.append("CMakeLists.txt: no project version")
    else:
        expect = version.group(1)
        changelog = open(os.path.join(root, "CHANGELOG.md")).read()
        if f"## v{expect}" not in changelog:
            problems.append(f"CHANGELOG.md: no section for v{expect}")

    for problem in problems:
        print(problem)
    print(f"{checked} relative links checked, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
