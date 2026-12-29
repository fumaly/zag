# Zag

Zag is a statically typed, compiled systems programming language. The compiler is written in C11 and uses the LLVM C API to produce native executables.

```zag
fn main() -> i32 {
    print("Hello, World!");
    return 0;
}
```

## Design

- Programs are compiled ahead of time: lexer, parser, semantic analysis, ZIR (Zag's intermediate representation), LLVM IR, object code.
- The runtime is a few hundred lines of C covering allocation, printing, string helpers and math passthroughs.
- There are no implicit conversions between numeric types. Integer literals adapt only to an annotated type.
- Values live on the stack by default. Heap memory is managed with `alloc`/`free`, and `defer` handles scope cleanup. There is no garbage collector.
- v0.0.2 adds a compile-time ownership and borrow analysis. It reports use-after-free, double free, use-after-move, returned references to locals, and conflicting mutable borrows. `unsafe` remains the explicit escape hatch.
- `zag check` is incremental: a persistent, content-hashed cache and a dependency graph let a no-op check skip parsing and type checking. Warm checks of a 3.6-million-line synthetic project measured 37-98 ms on the reference machine.
- Raw pointers are available inside `unsafe` blocks.
- Syntax uses keywords and braces, with no parentheses around conditions.
- Diagnostics give file, line, column, category and an explanation, plus a suggestion where possible.
- Hello World compiles in well under a second.
- The compiler source has one directory per stage.

## Features

- **Functions:** parameters, recursion, `void` returns, multiple return paths
- **Variables:** immutable `let`, mutable `mut` or `let mut`, type inference and annotations
- **Primitive types:** `bool`, `i8` to `i64`, `u8` to `u64`, `isize`, `usize`, `f32`, `f64`, `str`, `void`
- **Arrays:** fixed-size `[T; N]`, literals, repeat literals `[v; N]`, bounds-checked indexing
- **Structs:** literals, field access, copies, nesting, array fields
- **Strings:** UTF-8, lengths in bytes, `+`, `==`, `!=`, bounds-checked slicing `s[a..b]`
- **Pointers:** `*T` and `*mut T`, `&` and `&mut`, dereference and indexing, all inside `unsafe`
- **Control flow:** `if`/`else if`/`else`, `while`, `for i in a..b`, `break`, `continue`
- **Operators:** arithmetic, comparison, short-circuit logical, bitwise, shifts (the count is masked, so behavior is defined), compound assignment
- **Casts:** `expr as T` for numeric types and `bool`
- **`defer`:** runs on every scope exit (fallthrough, `return`, `break`, `continue`), innermost first
- **Heap:** `alloc(T, n)`, `free(p)`, and a `memory` module that includes `memory.size_of(T)`
- **Ownership checking:** use-after-free, double free, use-after-move, returned references to locals, conflicting `&mut` borrows, and leak warnings (v0.0.2)
- **Modules:** `import` works for standard library and local files (`import util;` finds `util.zag`). Circular imports produce a warning, and mutual recursion is supported.
- **Tooling:** optimization levels `-O0` to `-O3` through LLVM's new pass manager, and `zag fmt`, which formats from the AST

## Prerequisites

- An LLVM shared library and its C API headers
- CMake 3.16 or later
- A C11 compiler
- `cc`, `gcc` or `clang` for the final link (set `ZAG_CC` to override)

To install LLVM:

- **Debian/Ubuntu:** `sudo apt install llvm-19-dev` (versions 16 to 19 work)
- **Fedora:** `sudo dnf install llvm-devel`
- **macOS:** `brew install llvm && export PATH=$(brew --prefix llvm)/bin:$PATH`
- **Windows:** `choco install llvm`, or download from <https://releases.llvm.org/>

The repository includes the LLVM 19.1 C API headers in `third_party/llvm-c-19/include` (see `third_party/llvm-c-19/LICENSE-NOTICE`). CMake uses them when `llvm-config` is unavailable but a system `libLLVM-19.so` exists. The reference build was made this way.

## Build

```sh
git clone https://github.com/fumaly/zag
cd zag

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

You can run the compiler from the build tree, where it finds its runtime and standard library relative to itself:

```sh
./build/zag version
./build/zag run examples/hello.zag     # Hello, World!
./build/zag test tests/integration     # integration tests
```

To install it (binary in `bin/`, runtime and standard library under `lib/share`):

```sh
cmake --install build
```

## Usage

With `zag` installed, save the example above as `hello.zag`:

```sh
zag build hello.zag            # produces ./hello
zag run hello.zag              # compile and run
zag build --release hello.zag  # same as -O2
zag build -O3 hello.zag
zag emit-ir hello.zag          # print LLVM IR
zag check hello.zag            # incremental type-check
zag check --stats hello.zag    # show cache hits, misses and timings
zag check --clear-cache hello.zag
zag check --no-cache hello.zag
zag check --jobs 2 hello.zag
```

All commands:

```
zag version | help | init <name> | check <f> | build [flags] <f> | run <f>
zag emit-ir <f> | emit-zir <f> | test [dir] | fmt [--check] <f>

build flags: -O0..-O3, --release (= -O2), --target <t>, -o <name>,
            --out-dir <dir>, --emit-llvm, --emit-obj
check flags: --no-cache, --clear-cache, --stats, --timings, --why,
             --jobs N, --cache-dir <dir>, --no-ownership
targets:    x86_64-linux aarch64-linux x86_64-windows aarch64-windows
            x86_64-macos aarch64-macos
```

Exit codes: `0` success, `1` compile or test failure, `2` usage error.

## Platform support

Only native x86-64 Linux has been tested end to end (with LLVM 19.1).

| Target | Object emission | Linking and running |
| --- | --- | --- |
| x86_64-linux | Works | Works |
| aarch64-linux | Works | Untested; needs a cross-linker (`clang -target` and a sysroot) |
| x86_64/aarch64-macos | Works | Untested; needs the Apple SDK and `clang -target` |
| x86_64/aarch64-windows | Works | Untested; needs lld-link or MSVC |

If the linker can't handle a target, `zag` says so. See [Cross-compilation](docs/CROSS_COMPILATION.md).

## Incremental checking (v0.0.2)

`zag check` stores one cache entry per module under `.zag-cache/` next to the
root source file. Entries are keyed by the full content hash of the source,
never by timestamps. A module's interface is reused only when its own content
hash matches. Body results additionally require a fingerprint over the module
content, interface, compiler tag, and the global interface-context hash to
match, so a changed public type or signature invalidates dependents. A
whole-program manifest replays a no-op check without loading any modules.
Corrupt, stale or version-mismatched entries are treated as misses and
recomputed.

Measured on the reference machine (AMD EPYC 9B14, 4 vCPUs, 16 GB RAM,
Linux 6.8, LLVM 19.1.1):

| Project | Cold check | Warm no-op | Warm local body edit |
| --- | --- | --- | --- |
| 1 M lines (2,762 modules) | 1.12 s, 474 MB | 39 ms, 50 MB | not measured |
| 3.6 M lines, 2,253 modules | ~4 s | 37 ms | 132 ms (depth 500) |
| 3.6 M lines, 11,215 modules (deep chain) | 4.44 s, 1.78 GB | 98 ms | 398 ms (depth 5,000) |

The local-edit cost grows with import depth: the loader restores every
transitive interface, while semantic checking rechecks only one body. That is
the current bottleneck, not type checking. See
[Incremental compilation](docs/INCREMENTAL.md) and
[Benchmark results](docs/BENCHMARKS.md).

## Memory safety (v0.0.2)

The checker tracks ownership of `alloc` results and string concatenations
through locals and assignments. It diagnoses:

- use after `free`
- double free (including `free` plus `defer free`)
- use after move / free of a moved value
- returning a reference to a local
- taking `&mut` of a value that is already borrowed in the same expression
- owned values that are never freed (warning)

`unsafe` blocks suppress these checks, preserving the v0.0.1 escape hatch.
The analysis is deliberately a foundation, not a complete Rust-style borrow
checker. See [Memory safety](docs/MEMORY_SAFETY.md) for the exact rules and
unsupported cases.

## Limitations

- No incremental native code generation: `zag build` and `zag run` still
  compile and link from scratch. Only `zag check` uses the cache.
- No compiler daemon yet; each check is a fresh process.
- Ownership analysis is intraprocedural and module-local; it does not track
  ownership through function parameters, struct fields, or global state.
- Full cold checks of multi-million-line projects still use significant RAM
  (about 0.5 KB per source line). Warm checks are small (about 50 MB).
- No function overloading, methods, generics or traits
- No `enum`, `match`, closures or array slices
- No reference parameters; arguments are passed by value
- No pointer casts; `as` covers only numeric types and `bool`
- Fields accessed through a pointer need `(*p).field`
- `print` takes a single string
- No Unicode grapheme APIs
- `zag fmt` removes comments
- No 32-bit targets, inline assembly or compile-time reflection

## Documentation

- [Getting started](docs/GETTING_STARTED.md)
- [Language specification](docs/LANGUAGE_SPEC.md)
- [Compiler architecture](docs/COMPILER_ARCHITECTURE.md)
- [Memory model](docs/MEMORY_MODEL.md)
- [Memory safety checking](docs/MEMORY_SAFETY.md)
- [Incremental compilation](docs/INCREMENTAL.md)
- [Cache architecture](docs/CACHE.md)
- [LLVM backend](docs/LLVM_BACKEND.md)
- [Cross-compilation](docs/CROSS_COMPILATION.md)
- [Benchmarks](docs/BENCHMARKS.md)
- [Changelog](CHANGELOG.md)

The [`examples/`](examples/) directory covers variables, functions, control flow, structs, arrays, strings and memory.
