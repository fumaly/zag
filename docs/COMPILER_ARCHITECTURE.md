# Zag Compiler Architecture — v0.0.2

## Pipeline

```
Zag source
   |
   v  lexer/lexer.c          tokens (with file:line:col locations)
   |
   v  parser/parser.c        AST  (recursive descent, precedence climbing)
   |
   v  modules/modules.c      import resolution (std + local files, cycle check)
   |
   v  semantic/semantic.c    symbol tables, scopes, full type checking
   |
   v  zir/zir.c              ZIR: typed values, instructions, basic blocks
   |
   v  llvm/backend.c         LLVM IR (via the LLVM C API)
   |
   v  optimizer/optimizer.c  LLVM new pass manager, default<O0..O3>
   |
   v  LLVM verifier          module + per-function verification
   |
   v  LLVM target machine    object file emission (.o)
   |
   v  linker/linker.c        native link with the system C driver
   |
   v  executable
```

`compiler/cli/cli.c` drives the whole pipeline for every command; `main.c`
is a three-line entry point. All compiler memory comes from an arena that is
destroyed at the end of each compilation, so the compiler cannot leak by
construction.

## Incremental path (`zag check`)

`compiler/incremental/incremental.c` implements a separate driver that stops
after semantic analysis:

```
manifest hash check  ->  module graph load  ->  body checking  ->  cache write
   (no AST, no LLVM)      (cache or parse)      (misses only)      (atomic)
```

`compiler/cache/cache.c` owns the persistent store: per-module interface/body
entries and a whole-program manifest. Interfaces are encoded as deterministic
bytes and keyed by content hash; body results carry a fingerprint over the
source, interface, cache tag, and loaded-interface context. Any validation
failure is a miss, never a stale hit. See [Incremental compilation](INCREMENTAL.md)
and [Cache architecture](CACHE.md).

`zag build` and `zag run` continue to use the full pipeline; the cache is not
consulted for native code generation in v0.0.2.

## Stage details

### Lexer (`compiler/lexer`)
Single scanner with exact source locations. Handles the token set, number
literals (dec/hex/bin/oct, `_` separators), string escapes (`\xHH` included),
line and block comments, and reports invalid characters with locations.
`0b`/`0o` prefixes are stripped before integer conversion.

### Parser (`compiler/parser`)
Recursive descent, operator-precedence climbing for binaries. Notable rules:
- postfix chain: calls, indexing, slices `a[b..c]`, field access, `as` casts,
  struct literals (`Ident { ... }`);
- struct literals are *disabled* in `if`/`while` conditions and `for` bounds
  (the `no_struct_lit` flag) so `if flag {` parses as a body, not a literal —
  parenthesize to opt in;
- `defer` takes an expression statement / assignment / block;
- `extern fn ...;` is parsed but rejected by semantic analysis in user files;
- error recovery resynchronizes at plausible delimiters, so multiple errors
  surface in one pass.

### Modules (`compiler/modules`)
`import name;` → already-loaded? no-op. Otherwise: standard library path
(`<exe>/../std/name/name.zag` — walks up from the executable, honors
`ZAG_STD_DIR`) then local (`<dir-of-importing-file>/name.zag`). Parsing a
module recursively loads *its* imports; a module registered but not finished
loading that is imported again is reported as a circular-import **warning**
(the cycle is tolerable: all declarations register before bodies analyze).

### Semantic analysis (`compiler/semantic`)
Two and a half phases:
1. import graph loading; register every function (qualified names like
   `math.sqrt`) and struct; reject duplicates.
2. resolve all named types to struct declarations; reject unknown types and
   self-containing structs; resolve function signatures.
3. check every function body: scope stack, variable declaration/initialization
   checking, expression typing with **literal adaptation** (literals adopt an
   annotated type; everything else must match exactly), lvalue/mutability
   analysis, `unsafe` tracking for pointer operations, loop context for
   `break`/`continue`, return-path completeness (a non-void function must
   return on all paths), and intraprocedural ownership/borrow checks
   (use-after-free, double free, moves, returned local references, conflicting
   mutable borrows, leaks).

Everything the later stages need is stored on the AST itself (`e->type`,
`e->sym`, `e->fn`, `e->builtin`, resolved fields, etc.).

### ZIR (`compiler/zir`)
Zag's own IR, independent of LLVM: typed virtual values, address-based
loads/stores, and basic blocks.

```
fn fib : i32 (n: i32) {
  @0:n: i32
entry0:
  v0 = localaddr @n
  v1 = load v0
  v2 = const 2
  v3 = cmp< v1, v2
  v4 = br v3 -> then | else
  ...
}
```

Key properties:
- **Values** (ZVal) are instruction results; **locals** (ZLocal) are slots.
- Addressing flows through pointer values: `localaddr`, `fieldaddr`,
  `indexaddr` (with static length for bounds checks), or raw pointers.
- Rvalue aggregates needing an address are spilled to hidden locals.
- Short-circuit `&&`/`||`, loops, and bounds checks become explicit blocks.
- `defer` is lowered by *copying* the deferred statements onto every exit
  path (fallthrough / return / break / continue), innermost-first.
- `zag emit-zir` dumps this textual form (experimental format).

### LLVM backend (`compiler/llvm/backend.c`)
- Uses the LLVM C API exclusively (`LLVMContextCreate`, `LLVMModuleCreate...`,
  builders, `LLVMBuild*2` opaque-pointer-era calls).
- Type mapping: `bool`→i8, ints→iN, floats→float/double, `str`→`{ ptr, i64 }`,
  pointers→opaque `ptr`, arrays→`[N x T]`, structs→named literal structs.
- Two-phase function lowering: **all** functions are declared first (forward
  references), then bodies lowered; prologue allocas for every local in the
  entry block (mem2reg-friendly).
- Calls carry function types explicitly (with opaque pointers,
  `LLVMTypeOf(function)` is a *pointer* — re-deriving the uniqued function
  type is the correct approach).
- Bounds checks: compare (zext) index vs static length → branch to a call of
  the runtime trap + `unreachable`, continue in a merged block.
- Builtin lowering: `print` by argument type, `len`, `alloc` (size/align via
  the target data layout), `free`, `size_of`; string concatenation/equality via
  runtime calls; `platform.os()/arch()` become compile-time constants of the
  **target**.
- Every function and the whole module pass `LLVMVerifyFunction/Module`.

### Optimizer (`compiler/optimizer`)
`LLVMRunPasses` (new pass manager) with `default<O1/O2/O3>` and
verify-each enabled; `-O0` runs no passes. This genuinely changes the IR
(see the codegen unit test: at `-O2` allocas are promoted and constants fold).

### Object emission + linking
`LLVMTargetMachineEmitToFile` (object) with the triple from `--target` or the
host default; the datalayout comes from the target machine. The final link
uses the host C driver (`cc`/`gcc`/`clang`, overridable with `ZAG_CC`) with
the Zag runtime C sources (`runtime/**/*.c`, discovered relative to the
compiler executable) and `-lm`. Cross links require a target-capable driver
(`clang -target ...`); otherwise the linker errors clearly.

## Testing

- **Unit tests** (`tests/unit/`): CTest binaries over the compiler's own
  code — lexer, parser, semantic (positive and negative), codegen (ZIR shape,
  verification, optimization effect).
- **Integration** (`tests/integration/`): each `.zag` file is compiled and
  executed by `zag test`; stdout must match `file.zag.out` and the exit code
  must match `file.zag.code` (default 0). Files without `main` are skipped as
  module helpers.
- **Benchmarks** (`tests/benchmarks/`): paired `.zag`/`.c` programs, see
  `docs/BENCHMARKS.md`.

## Repository layout

```
compiler/   cli, common, diagnostics, lexer, ast, parser, types,
            semantic, modules, zir, llvm (backend), optimizer, linker,
            incremental, cache
runtime/    C runtime: core, memory, strings, io, math, platform
std/        standard library modules (Zag source with extern fns)
examples/   8 sample programs
tests/      unit, integration, incremental, benchmarks
docs/       spec, architecture, memory model, memory safety, incremental,
            cache, backend, cross, benchmarks
third_party/ vendored LLVM C API headers (19.1) + attribution
```
