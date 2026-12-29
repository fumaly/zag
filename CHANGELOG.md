# Changelog

All notable changes to the Zag language and compiler are documented here.
Zag uses a sequential three-component version scheme (v0.0.1, v0.0.2, ...);
the final component increments every release and the scheme never jumps.

## v0.0.1 — 2026-12-26

First public release: a complete compiling pipeline from source to native
executable.

### Language

- Static, strong typing with 16 primitive types (`bool`, `i8..i64`,
  `u8..u64`, `isize`, `usize`, `f32`, `f64`, `str`, `void`), arrays
  `[T; N]`, pointers `*T`/`*mut T`, and nominal structs.
- Functions with parameters, void returns, recursion, and return-path
  checking.
- Control flow: `if`/`else if`/`else`, `while`, `for i in a..b`, `break`,
  `continue`, `return`.
- Expressions: full operator set with correct precedence; short-circuit
  `&&`/`||`; bitwise ops with defined shift semantics (count masked);
  wrapping signed overflow; explicit numeric/bool casts (`e as T`).
- Variables: `let` (immutable), `mut`/`let mut` (mutable), inference and
  annotations, literal type adaptation.
- Structs: literals, field access, value copies, nesting, arrays-in-structs.
- Arrays: literals, repeat literals `[v; N]`, bounds-checked indexing and
  assignment.
- Strings: UTF-8 slices (byte lengths), concatenation, equality, bounds-
  checked slicing.
- Pointers: `&`/`&mut`, dereference, pointer indexing — all pointer
  dereference/indexing confined to `unsafe` blocks.
- `defer` on every scope-exit path (fallthrough, return, break, continue),
  innermost-first.
- Modules: `import name;` for the six standard-library modules and local
  files; recursion into module imports; circular imports detected and
  reported as warnings (mutual recursion supported).
- Builtins: `print`, `len`, `alloc(T, n)`, `free`.

### Compiler

- C11 implementation, CMake build, LLVM C API backend (tested with LLVM
  19.1.1).
- Pipeline: lexer → parser → modules → semantic analysis → ZIR → LLVM IR →
  verification → optimization → object emission → native link.
- ZIR: Zag's own typed IR with values/instructions/basic blocks; textual
  dump via `zag emit-zir`.
- Optimization levels `-O0..-O3` through the LLVM new pass manager.
- Diagnostics: file:line:column, category, message, hints; deterministic;
  error cap; useful recovery.
- `zag` CLI: `version help init check build run emit-ir emit-zir test fmt`
  with documented exit codes (0/1/2).
- Cross targets: x86_64/aarch64 × linux/windows/macos object emission;
  native x86-64 Linux verified end-to-end; honest, actionable errors when a
  toolchain is missing.
- Runtime (C): fail-fast allocator, print helpers, string helpers, math
  passthroughs, bounds/slice traps with source locations.
- Standard library modules: `core`, `io`, `strings`, `math`, `memory`
  (incl. compile-time `size_of`), `platform` (compile-time `os`/`arch`).

### Testing & tooling

- Unit tests (lexer, parser, semantic, codegen) under CTest.
- Integration suite: 14 programs with expected stdout/exit codes run by
  `zag test`.
- Benchmark suite: paired Zag/C programs (`tests/benchmarks/`), measured
  results in `docs/BENCHMARKS.md`.
- `zag fmt`: real AST-based formatter (`--check` mode included).
- CI builds and runs the full test suite natively on Linux, macOS, and
  Windows runners.

### Fixed

- `zag build` without `-o` now writes the executable to the current
  directory instead of a temporary directory that was deleted immediately.
- Native Windows builds: LLVM-C library discovery, temporary build
  directories, directory enumeration for `zag test`, MSVC/clang link
  invocation, and byte-exact stdout (no CRLF translation).
- Windows x64 ABI: extern `str` parameters are lowered to `ptr`+`len` and
  returned strings are written through an out pointer, so the standard
  string, I/O, and panic helpers link and run correctly.
- `zag test` normalizes CRLF in expected output and selects
  `<test>.zag.out.<os>` when present (`platform.os()` differs per host).
- Native macOS builds: `mkdtemp` and dyld declarations are visible under
  the strict C11 feature macros.
- CI installs LLVM from the runner's package manager (or Homebrew/Chocolatey)
  instead of failing on distributions that `llvm.sh` does not support, and
  the full build/test matrix passes on Linux, macOS, and Windows.

### Known limitations

See the honest list in `README.md`; notably: no generics/traits/overloads,
no pointer casts, `fmt` drops comments, defer doesn't run on process
traps, string concatenation is ~12x slower than tuned C in the benchmark
(runtime-call boundary, not inlined yet).
