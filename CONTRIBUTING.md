# Contributing to Zag

Thank you for your interest in making Zag better.

## Ground rules

- The compiler and runtime are written in **C11** (not C++, Rust, Go, or
  anything else). Build scripts may use their native languages (CMake, CI
  YAML, shell).
- LLVM is used through its **C API** wherever practical.
- No fake implementations: a stub that pretends to work is worse than an
  honest "not implemented" diagnostic.
- Versioning: sequential `v0.0.x` — the patch number increments every
  release; it never jumps to `0.1` or `1.0` (see `CHANGELOG.md`).
- No compiler crashes on malformed input: any panic/segfault on user source
  is a bug.

## Setting up

```sh
git clone <repository-url>
cd zag
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure     # unit + integration tests
./build/zag test tests/integration
```

## Layout

| Directory | What lives there |
| --------- | ---------------- |
| `compiler/common` | arena, buffers, lists, file IO |
| `compiler/diagnostics` | error/warning reporting |
| `compiler/lexer`, `parser`, `ast` | front end |
| `compiler/types`, `semantic`, `modules` | checking & imports |
| `compiler/zir` | Zag's intermediate representation |
| `compiler/llvm` | LLVM backend |
| `compiler/optimizer`, `linker` | passes and native linking |
| `compiler/cli` | command interface |
| `runtime` | C runtime linked into Zag programs |
| `std` | standard library modules (Zag source) |
| `tests` | unit / integration / benchmarks |

## Working on the compiler

- Memory: everything compile-side comes from arenas (`common/`) destroyed at
  end of compilation. If you allocate outside an arena, you must free it on
  every path, including error paths.
- Every user-visible feature needs: semantic checks, diagnostics with
  locations + hints, ZIR lowering, backend lowering, and tests (positive AND
  negative cases).
- New language features update the matching page under `docs/language/` in the
  same commit; docs must match the implementation exactly.
- Diagnostics format: `file:line:col: error: message` plus an optional
  `  hint:` line. Deterministic order, no colors.

## Testing expectations

- `ctest` and `zag test tests/integration` must both pass before any PR is
  merged.
- Add an integration test (`tests/integration/your_feature.zag` +
  `your_feature.zag.out`) for user-visible behavior; add a `.code` file if
  the expected exit status is non-zero.
- Compiler-internal behavior gets a unit test in `tests/unit/`.
- Performance-sensitive changes should re-run `tests/benchmarks/run.sh` and
  `tests/benchmarks/scale.py` and update `docs/benchmarks.md` honestly
  (regressions are recorded, not hidden).

## Style

- C11, 4-space indent, braces on the same line, single blank line between
  functions in a group.
- Small helpers above their users; files stay under ~1000 lines — split by
  stage when they grow.
- Every file opens with a comment explaining what it does and the key
  invariants.
- Error paths first where practical; no silent failures.

## Committing

- Conventional, imperative subject lines ("Add repeat array literals").
- Reference the issue when one exists.
- Don't claim anything works that you haven't run — including "tests pass".
- If you change the language, update `skills/zag/references/` too: its
  examples are compiled by `skills/zag/validate.py`.
