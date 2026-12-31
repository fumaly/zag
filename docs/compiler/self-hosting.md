# Self-hosting

Zag is moving toward a compiler written in Zag. v0.0.5 does **not** claim that
Zag compiles itself. It establishes the bootstrap boundary, ports the lexer,
and proves equivalence with differential tests against the C compiler.

## Why self-hosting

- The compiler is the largest Zag program we can write, so it exercises the
  language under real pressure: source buffers, byte scanning, dynamic token
  vectors, diagnostics, explicit allocation and pointer-based mutation.
- Writing the compiler in Zag makes language costs visible. A missing dynamic
  array or byte-access primitive shows up immediately, instead of being hidden
  behind C.
- A self-hosted compiler is the strongest compatibility test: if the language
  cannot express its own compiler safely, the feature set is not finished.

The C11 compiler remains the trusted implementation. It is not being replaced.

## Stages

```
Stage 0   compiler/*.c, LLVM C API      trusted bootstrap compiler
             |
             | compiles
             v
Stage 1   compiler/selfhost/**/*.zag   Zag-written components
             |
             | differential tests against Stage 0
             v
Stage 2   complete compiler in Zag     planned, not present in v0.0.5
```

### Stage 0: C bootstrap

- `compiler/lexer`, `compiler/parser`, `compiler/semantic`, `compiler/zir`,
  `compiler/llvm`, `compiler/optimizer`, `compiler/linker`, `compiler/cache`
  and `compiler/cli` are C11.
- The backend is the LLVM 19 C API.
- Every command (`check`, `build`, `run`, `fmt`, ...) still uses Stage 0.
- Stage 0 is the reference for all differential tests.

### Stage 1: Zag-written components

| Component | Stage 0 (C) | Stage 1 (Zag) | Status |
| --- | --- | --- | --- |
| Token definitions | `compiler/lexer/lexer.h` | `compiler/selfhost/lexer/lexer.zag` | ported |
| Source positions / line tracking | `compiler/lexer/lexer.c` | `compiler/selfhost/lexer/lexer.zag` | ported |
| Byte / source-buffer utilities | `compiler/lexer/lexer.c` | `compiler/selfhost/lexer/lexer.zag` | ported |
| Diagnostics (codes, positions) | `compiler/diagnostics` | `compiler/selfhost/lexer/lexer.zag` | ported for lexer diagnostics |
| Lexer | `compiler/lexer/lexer.c` | `compiler/selfhost/lexer/lexer.zag` | ported, differential-tested |
| Parser | `compiler/parser` | — | planned |
| Semantic analysis | `compiler/semantic` | — | planned |
| ZIR / LLVM backend | `compiler/zir`, `compiler/llvm` | — | planned |

The lexer is deliberately the first component: it is self-contained, has a
small stable interface (source bytes in, token records out), and exposes the
language gaps that matter for the next stage.

### Stage 2: complete self-hosted compiler

Planned. It becomes real only when the Zag implementation can compile its own
complete source, pass the independent test suite, and reproduce Stage 1. v0.0.5
does not contain Stage 2, a self-hosted parser, a self-hosted backend, or a
self-hosted build of `zag`.

## Building the Zag lexer

Stage 0 must be built first:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

./build/zag build compiler/selfhost/lexer/driver.zag -o build/zlexer
```

The whole Stage 0 → Stage 1 check is reproducible with:

```sh
scripts/bootstrap.sh build
```

It records the C compiler, CMake and Zag versions, builds the lexer with
Stage 0, runs the differential suite, and runs the bootstrap smoke tests.

`driver.zag` reads a program from stdin and prints one record per token:

```
kind
line
col
text_len
text
```

Diagnostics follow as `100 + code`, `line`, `col`, `0`, and an empty text line.
Token numbers mirror `TokKind` in `compiler/lexer/lexer.h`; diagnostic codes are
listed at the top of `lexer.zag`.

The C reference produces the same stream:

```sh
./build/lexer_ref file.zag
```

## Differential testing

```sh
ctest --test-dir build -R zag_selfhost_lexer --output-on-failure
```

`tests/differential/lexer_diff.py`:

1. builds the Zag driver with Stage 0 (this is the bootstrap build test);
2. runs the C reference and the Zag driver on every example, standard-library
   module, the self-hosted sources themselves, 16 hand-written edge cases, and
   60 deterministic random inputs (500 with `--fuzz 500`);
3. compares the complete byte stream: token kinds, lines, columns, source text,
   and diagnostic codes and positions.

v0.0.5 result: **532/532 inputs identical**, including 500 fuzz inputs. The
in-tree CTest runs 92 inputs (32 fixed plus 60 fuzz); the larger
500-input fuzz run is available on demand.

The test intentionally compares the *raw* token text including quotes. Numeric
values and decoded string bytes are not materialized by the Zag lexer yet, so
they are not compared; that is the next porting step.

## Interoperability

v0.0.5 does not load Zag code into the C compiler process. The boundary is a
process boundary and a canonical byte stream:

- Stage 0 reads the source file and writes the reference token stream.
- Stage 1 reads the same source and writes the same token stream.
- The test compares bytes; no ABI, plugin loader, or shared memory is involved.

This is intentional. A plugin ABI would freeze arena layouts, diagnostic
structures and ownership rules before the language can express them well. The
first real in-process interface will be a small C ABI with:

- caller-owned source buffer (`ptr`, `len`), borrowed for the call;
- a token buffer allocated by the component and released by an explicit
  `free_tokens` entry point;
- diagnostics returned as records (`code`, `line`, `col`), with message text
  owned by the caller or interned in a caller-provided arena;
- no longjmp, no hidden global state, and no callbacks for the first version.

The current Stage 1 driver already follows those ownership rules: the token
and diagnostic vectors are allocated with `alloc`, returned by value, and
freed exactly once by the caller.

## Language capabilities for the next stages

The lexer port needed and received:

- `io.read_all()`: read the whole of stdin into an owned `str`;
- `strings.byte_at(s, i)`: bounds-checked byte access without copying a slice;
- module-local unqualified function calls inside imported modules (Stage 0 bug
  fix; needed because every real component calls its own helpers).

Still missing for a parser or semantic analyzer:

- dynamic arrays with type-safe growth (the lexer hand-rolls `TokVec`);
- string builders that do not require concatenation round-trips;
- hash maps and sets;
- tagged unions / sum types and `match`;
- generics or another way to reuse containers;
- file write/read APIs beyond stdin/stdout;
- a stable way to pass structs and callbacks across a C ABI boundary.

These are planned only when a concrete port needs them. v0.0.5 does not add a
feature merely to match another language.

## Limitations

- Only the lexer is written in Zag; every compiler decision still runs in C.
- The Zag lexer does not decode numeric values or string escapes yet.
- The driver is an executable, not a library; in-process FFI is planned.
- No self-hosted parser, checker, ZIR builder, backend or linker.
- No claim of self-hosting. `zag` is still built by the C11 compiler.
