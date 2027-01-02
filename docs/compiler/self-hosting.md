# Self-hosting

Zag is moving toward a compiler written in Zag. v0.0.6 does **not** claim that
Zag compiles itself. It ports the lexer **and the parser** to Zag, adds the
Zag-written AST they share, and requires both front ends to agree byte for byte
with the C implementation on every input, including malformed ones.

## Why self-hosting

- The compiler is the largest Zag program we can write, so it exercises the
  language under real pressure: source buffers, byte scanning, dynamic token
  vectors, tree construction, diagnostics, explicit allocation and pointer-based
  mutation.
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
Stage 1   compiler/selfhost/*.zag       Zag-written front end (lexer, AST, parser)
             |
             | differential tests against Stage 0
             v
Stage 2   complete compiler in Zag      planned: checker, ZIR, backend, linker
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
| Token definitions | `compiler/lexer/lexer.h` | `compiler/selfhost/lexer.zag` | ported |
| Source positions / line tracking | `compiler/lexer/lexer.c` | `compiler/selfhost/lexer.zag` | ported |
| Byte / source-buffer utilities | `compiler/lexer/lexer.c` | `compiler/selfhost/lexer.zag` | ported |
| Lexer diagnostics | `compiler/diagnostics` | `compiler/selfhost/lexer.zag` | ported |
| Lexer | `compiler/lexer/lexer.c` | `compiler/selfhost/lexer.zag` | ported, differential-tested |
| AST storage and traversal | `compiler/ast/ast.h` | `compiler/selfhost/ast.zag` | ported (index-addressed pool) |
| Parser | `compiler/parser/parser.c` | `compiler/selfhost/parser.zag` | ported, differential-tested |
| Parser diagnostics and recovery | `compiler/parser/parser.c` | `compiler/selfhost/parser.zag` | ported |
| Semantic analysis | `compiler/semantic` | — | planned |
| ZIR / LLVM backend | `compiler/zir`, `compiler/llvm` | — | planned |

The lexer was the first component: it is self-contained, has a small stable
interface (source bytes in, token records out), and exposed the language gaps
that the parser then had to solve. The parser is the second and largest port so
far: 1,275 lines of Zag against 1,047 lines of C, producing the same tree, the
same diagnostics and the same recovery decisions. The Zag version is longer
because it carries the AST pool and the dump format, and because it spells out
type and node bookkeeping that C hides behind structs and macros.

### Stage 2: complete self-hosted compiler

Planned. It becomes real only when the Zag implementation can compile its own
complete source, pass the independent test suite, and reproduce Stage 1. v0.0.6
does not contain Stage 2: there is no Zag checker, no Zag ZIR builder, no Zag
backend and no self-hosted build of `zag`.

## Building the Zag front end

Stage 0 must be built first:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

./build/zag build compiler/selfhost/lexer_driver.zag  -o build/selfhost-zlexer
./build/zag build compiler/selfhost/parser_driver.zag -o build/selfhost-zparser
```

The whole Stage 0 → Stage 1 check is reproducible with:

```sh
scripts/bootstrap.sh build
```

It records the C compiler, CMake and Zag versions, builds both Zag drivers with
Stage 0, runs both differential suites, and runs the bootstrap smoke tests.

`lexer_driver.zag` reads a program from stdin and prints one record per token:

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

`parser_driver.zag` reads a program from stdin and prints the normalized AST,
then the lexer and parser diagnostics, one field per line. The AST dump format
is documented at the top of `ast.zag`.

The C references produce the same streams:

```sh
./build/lexer_ref file.zag     # token stream
./build/ast_ref   file.zag     # AST + diagnostics
```

## The Zag AST

`compiler/selfhost/ast.zag` is a flat, index-addressed tree, not an object
hierarchy:

- a node is an `i32` index into `Pool.nodes`, and `0` is the null node;
- children are `i32` indices stored in a separate array; each node records a
  `(koff, nkids)` range, so fixed-arity kinds stay compact and traversal is
  cache-friendly;
- both arrays grow by doubling and the whole tree is released by one
  `pool_free()`;
- every node carries a line/column, so diagnostics and differential dumps
  report source positions without a side table.

Kind names are strings rather than integer tags. Zag has no module-level
constants, so an integer tag table could only be repeated as magic numbers at
every call site; strings keep the tree self-describing and make the
differential dump trivial. Integer tags become worthwhile once Zag can declare
compile-time constants.

## Differential testing

```sh
ctest --test-dir build -R 'zag_selfhost' --output-on-failure
```

`tests/differential/lexer_diff.py` builds the Zag lexer driver with Stage 0
(the bootstrap build test), runs the C reference and the Zag driver on every
example, standard-library module, the self-hosted sources themselves,
hand-written edge cases and deterministic random inputs, and compares the
complete byte stream: token kinds, lines, columns, source text, and diagnostic
codes and positions.

`tests/differential/parser_diff.py` does the same for the parser: it compares
the normalized AST dump and the diagnostic stream, so a syntax error must be
reported at the same position with the same message and the recovered tree must
have the same shape. The corpus is the examples, the standard library, the
Zag-written compiler sources, 33 hand-written edge cases (empty file, missing
semicolon, unclosed brace, unterminated string, 60-deep parentheses, 40-deep
blocks, a 200-term expression chain, 40 functions, CRLF input, non-ASCII
bytes, garbage) and deterministic random inputs from a fixed alphabet.

v0.0.6 results:

| Suite | In-tree CTest | Full run |
| --- | --- | --- |
| Lexer | 95 inputs | 3032/3032 with `--fuzz 3000` |
| Parser | 88 inputs | 3045/3045 with `--fuzz 3000` |

Every mismatch is a test failure; `--keep <dir>` saves the input and both
streams for a failing case. No discrepancies are currently known, and every
discrepancy found during the port is a permanent case in `EDGE_CASES` or
`CORPUS`. Raising `--fuzz` to 3000 late in the release found three of them, all
in the Zag lexer: a block comment that reaches EOF exactly at a line start
reported column 0 instead of 1, diagnostics inside a string that spans lines
through `\` + newline reported the string's first line instead of the current
one, and a truncated `\x` escape at EOF aborted the driver with an
out-of-bounds slice instead of emitting the token and two diagnostics.

The lexer test intentionally compares the *raw* token text including quotes.
Numeric values and decoded string bytes are not materialized by the Zag lexer
yet, so they are not compared; the Zag parser compares numeric literals as
source text for the same reason.

## Interoperability

v0.0.6 does not load Zag code into the C compiler process. The boundary is a
process boundary and a canonical byte stream:

- Stage 0 reads the source file and writes the reference token/AST stream.
- Stage 1 reads the same source and writes the same stream.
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

The Stage 1 drivers already follow those ownership rules: the token, node and
diagnostic vectors are allocated with `alloc`, returned by value, and freed
exactly once by the caller.

## Language capabilities for the next stages

The lexer port needed and received:

- `io.read_all()`: read the whole of stdin into an owned `str`;
- `strings.byte_at(s, i)`: bounds-checked byte access without copying a slice;
- module-local unqualified function calls inside imported modules (Stage 0 bug
  fix; needed because every real component calls its own helpers).

The parser port needed and received:

- **module-scoped type names.** A module's structs resolve by their unqualified
  name inside that module, and two modules may declare the same struct name.
  Type positions accept the qualified form `module.Type`, in signatures, local
  declarations, `alloc(Type, n)` and `memory.size_of(Type)`. Without this, a
  multi-module compiler could not have two node types with the same name in two
  modules, which is the normal shape of a front end.
- **a crash fix**: a field access on a named type that failed to resolve now
  reports `unresolved struct type` instead of dereferencing a null struct
  declaration.

Still missing for a semantic analyzer:

- dynamic arrays with type-safe growth (the lexer and parser hand-roll `TokVec`
  and the AST pool's grow-by-doubling);
- string builders that do not require concatenation round-trips;
- hash maps and sets;
- tagged unions / sum types and `match` — the AST currently uses a string kind
  plus a fixed child layout instead;
- generics or another way to reuse containers;
- forward declarations, so mutually recursive descent functions do not have to
  be fused into one function (the parser fuses expression and statement parsing
  for this reason);
- module-level constants (token kinds and node kinds are documented integers);
- file write/read APIs beyond stdin/stdout;
- a stable way to pass structs and callbacks across a C ABI boundary.

These are planned only when a concrete port needs them. v0.0.6 does not add a
feature merely to match another language.

## Limitations

- The lexer, AST and parser are written in Zag; checking, code generation,
  linking and the driver still run in C.
- The Zag lexer does not decode numeric values or string escapes yet, and the
  Zag AST stores literals as source text.
- The Stage 1 components are executables, not libraries; in-process FFI is
  planned.
- No self-hosted semantic analyzer, ZIR builder, backend or linker.
- No claim of self-hosting. `zag` is still built by the C11 compiler.
