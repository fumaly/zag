# Zag

Zag is a statically typed, compiled systems programming language. The compiler
is written in C11, uses the LLVM C API for code generation, and links a small C
runtime. Programs are ahead-of-time compiled to native executables with no
garbage collector.

```zag
fn main() -> i32 {
    print("Hello, World!");
    return 0;
}
```

## What Zag is

- **Brace-and-keyword syntax**, no parentheses around conditions:
  `if x > 0 { ... }`, `for i in 0..10 { ... }`.
- **Explicit types, no implicit numeric conversion.** Integer literals adapt to
  the annotated type; everything else is cast with `expr as T`.
- **Value semantics.** Structs and fixed-size arrays copy on assignment. Heap
  memory comes from `alloc`/`free`, and `defer` runs cleanup on every scope
  exit.
- **`unsafe` where it belongs.** Raw pointers, dereference and pointer indexing
  live inside `unsafe` blocks; safe code still gets runtime bounds checks on
  fixed arrays.
- **An ownership and borrow checker** that is intraprocedural: it reports
  use-after-free, double free, use-after-move, returned references to locals and
  conflicting `&mut` borrows, plus leak warnings.
- **Incremental checking** with a content-hashed, per-module cache.
- **A bootstrap path to self-hosting**: the lexer is written in Zag and
  differential-tested against the C compiler. The C compiler remains Stage 0.

## What Zag is not

- Not memory safe in the Rust sense: the ownership analysis does not flow
  through function boundaries or track struct fields, and it can miss bugs. See
  [memory](docs/language/memory.md) for the exact rules.
- Not finished: there are no generics, traits, closures, threads or `match`
  expressions, and there is no incremental *native* build.

## Install

Requirements: a C11 compiler, CMake 3.20+, and LLVM 19 (`libLLVM.so.19.1` with
the C API headers). A system C driver (`cc`, `gcc` or `clang`) performs the
final link.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/zag run examples/hello.zag
```

Debian/Ubuntu: `sudo apt install llvm-19-dev`. Fedora:
`sudo dnf install llvm19-devel`. macOS: `brew install llvm`. LLVM 16–19 work;
the reference build links LLVM 19.1.1. The repository also vendors the LLVM
19.1 C API headers in `third_party/llvm-c-19/` for systems that have `libLLVM`
but no `llvm-config`.

## Usage

```sh
zag init myapp            # scaffold a project
zag check main.zag        # incremental type-check
zag build -O2 main.zag    # native executable
zag run main.zag          # build and run
zag fmt main.zag          # canonical formatting
zag test                  # run the integration suite
zag help                  # all commands and flags
```

`zag check` keeps a cache in `.zag-cache/` next to the root file. A no-op check
hashes the sources and replays the previous result; a body-only edit rechecks
one module. See [docs/cli.md](docs/cli.md) and
[docs/compiler/incremental-compilation.md](docs/compiler/incremental-compilation.md).

## Language

```zag
import math;

struct Vec2 { x: f64, y: f64 }

fn length(v: Vec2) -> f64 {
    return math.sqrt(v.x * v.x + v.y * v.y);
}

fn main() -> i32 {
    let points: [Vec2; 2] = [
        Vec2 { x: 3.0, y: 4.0 },
        Vec2 { x: 1.0, y: 0.0 }
    ];

    mut total: f64 = 0.0;
    for i in 0..2 {
        total += length(points[i]);
    }
    print(total);
    return 0;
}
```

Implemented: functions and recursion, `let`/`mut` bindings, `bool`, `i8`–`i64`,
`u8`–`u64`, `isize`, `usize`, `f32`, `f64`, `str`, `void`, fixed arrays with
bounds checks, structs, strings (byte length, `+`, `==`, slicing), raw pointers
inside `unsafe`, `if`/`else`, `while`, `for i in a..b`, `break`, `continue`,
`defer`, casts, modules, the standard library (`math`, `strings`, `io`,
`memory`, `platform`, `core`), and LLVM optimization from `-O0` to `-O3`.

Not implemented: generics, traits/interfaces, closures, threads, `match`,
operator overloading, exceptions, and a package manager.

Details: [syntax](docs/language/syntax.md), [types](docs/language/types.md),
[memory](docs/language/memory.md), [modules](docs/language/modules.md),
[standard library](docs/standard-library.md).

## Performance

Reference machine: 4 vCPU AMD EPYC 9B14, 16 GB RAM, Linux 6.8, LLVM 19.1.1,
release build. Full numbers and methodology:
[docs/benchmarks.md](docs/benchmarks.md).

Compiler time, hello world: 2 ms to check, 19 ms to emit IR, 46 ms to build
and link a native executable (37 ms is what `cc -O2` alone costs). The first
build compiles the runtime C sources once (230 ms); later links reuse cached
runtime objects. LLVM is loaded on first use, so check-only commands never map
it: `zag version` and `zag check` start in about 2 ms and use under 3 MB.

Incremental checking, synthetic module chains (v0.0.5):

| Project | Cold check | Warm no-op | Body edit |
| --- | --- | --- | --- |
| 100k lines | 58 ms | 2.2 ms | 2.3 ms |
| 1M lines | 571 ms | 13.3 ms | 13.3 ms |
| 3.6M lines | 2.37 s | 52 ms | 53 ms |
| 3.6M lines, wider modules | 1.61 s | 11 ms | 11 ms |

Against v0.0.4 on the same machine: cold checks are 14–21 % faster, warm no-op
checks are 21–41 % faster, body edits are 28–41 % faster, and peak memory is
6–10 % lower.

Runtime, compared with equivalent C programs at `-O2` (median of 5, ms):
integer loops 43 vs 53, float loops 38 vs 37, calls 2 vs 2, array walks 12 vs 14,
1M alloc/free 11 vs 10, 100k string appends 3 vs 2, recursive `fib(32)` 7 vs 5.
Zag is at parity with C except for recursion, where GCC inlines `fib` into
itself and LLVM does not.

Cold-check peak memory is 259 MB for 1M lines and 1.05 GB for 3.6M lines,
because a cold check keeps every module's declarations alive; statement and
expression arenas are released after each module is checked. A warm check is
12 MB. `zag check --low-memory` keeps only declarations resident and reparses
each body while checking, lowering the 3.6M-line peak to 535 MB at a 13–30 %
time cost.

## Platform support

- Verified: x86-64 Linux (full pipeline, tests, benchmarks).
- Object emission is verified for `aarch64-linux`; linking needs a cross
  toolchain. Windows and macOS targets use the same LLVM machinery and are
  built natively in CI.
- See [cross-compilation](docs/compiler/cross-compilation.md).

## Documentation

- [Getting started](docs/getting-started.md)
- Language: [syntax](docs/language/syntax.md), [types](docs/language/types.md),
  [memory](docs/language/memory.md), [modules](docs/language/modules.md)
- Compiler: [architecture](docs/compiler/architecture.md),
  [incremental compilation](docs/compiler/incremental-compilation.md),
  [self-hosting](docs/compiler/self-hosting.md),
  [cross-compilation](docs/compiler/cross-compilation.md)
- [CLI reference](docs/cli.md), [standard library](docs/standard-library.md),
  [benchmarks](docs/benchmarks.md)
- [CHANGELOG](CHANGELOG.md), [CONTRIBUTING](CONTRIBUTING.md)

## For AI agents

`skills/zag/` contains an Agent Skill ([agentskills.io](https://agentskills.io/specification)
standard) that teaches coding agents to write, compile, debug and test Zag
programs. Point your agent at `skills/zag/SKILL.md`; it loads the language and
standard-library references only when needed. `skills/zag/validate.py` checks
the skill's metadata and compiles every example in it with the real compiler. What was validated, and
what was not, is recorded in [skills/zag/README.md](skills/zag/README.md).

## Contributing

The compiler has one directory per stage under `compiler/`, the C runtime is in
`runtime/`, the standard library in `std/`, and the tests in `tests/`.
`ctest --test-dir build` runs the unit, integration and incremental suites. See
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

MIT. See [LICENSE](LICENSE). The vendored LLVM C API headers keep their own
notice in `third_party/llvm-c-19/LICENSE-NOTICE`.
