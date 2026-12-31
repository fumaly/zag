# Compiler architecture

## Pipeline

```
Zag source
   |  lexer            tokens with file:line:col locations
   v  parser           AST (recursive descent, precedence climbing)
   v  modules          import resolution: standard library then local files
   v  semantic         symbol tables, scopes, type checking, ownership checks
   v  zir              Zag IR: typed values, instructions, basic blocks
   v  llvm backend     LLVM IR through the LLVM C API
   v  optimizer        LLVM new pass manager, default<O0..O3>
   v  target machine   object file
   v  linker           system C driver + Zag runtime
```

`zag check` stops after semantic analysis and runs a separate incremental
driver (see [incremental compilation](incremental-compilation.md)).

The C implementation is Stage 0 of the bootstrap: it is the compiler you are
running and the reference for the components being ported to Zag. The lexer is
the first Stage 1 component; see [self-hosting](self-hosting.md).

All compiler memory comes from arenas that are destroyed at the end of a
compilation, so the compiler cannot leak by construction. The one long-lived
allocation is the standard-input buffer used by `zag fmt`.

Arenas are used in three shapes:

- **Persistent**: the `zag check` driver arena holds the AST, module
  interfaces and semantic state of the whole project, because body checking
  needs every module's declarations.
- **Per-module scratch**: the lexer's token list and the interface-encoding
  buffer are released as soon as the module's AST has copied what it keeps.
- **Per-function scratch** (`Sem.scratch`): scope maps and variable lists for
  one function body, reset for the next function and destroyed when body
  checking finishes.

Node sizes matter because a cold check keeps them all: `Expr` is 64 bytes,
`Stmt` 64 bytes and `Token` 48 bytes, with the union payload inline and
literals sharing one 64-bit value slot. Tokens point into the source buffer
rather than copying text, and identifiers are interned per compilation.

LLVM is not linked against the compiler binary. `compiler/llvm/llvm_dyn.c`
opens `libLLVM` with `dlopen` the first time a symbol is needed, so a
check-only process never maps it (about 50 MB of address space). A build with
`-DZAG_LLVM_DYNAMIC=OFF` links LLVM into the binary directly, which is the
fallback for platforms where the shared library cannot be found at runtime.

## Source layout

| Directory | Contents |
| --- | --- |
| `compiler/common` | arenas, string buffers, pointer lists, hashing, file IO, process spawning |
| `compiler/diagnostics` | error/warning collection and printing |
| `compiler/lexer`, `compiler/parser`, `compiler/ast` | front end |
| `compiler/types`, `compiler/semantic`, `compiler/modules` | checking and imports |
| `compiler/zir` | Zag intermediate representation |
| `compiler/llvm` | LLVM backend |
| `compiler/optimizer`, `compiler/linker` | passes and native linking |
| `compiler/incremental`, `compiler/cache` | `zag check` cache |
| `compiler/cli` | command interface |
| `compiler/selfhost` | Stage 1 components written in Zag (see [self-hosting](self-hosting.md)) |
| `tests/differential` | Stage 0 vs Stage 1 equivalence tests |
| `runtime` | C runtime linked into Zag programs |
| `std` | standard library modules |
| `third_party` | vendored LLVM 19.1 C API headers |

## Lexer

Single scanner producing a token list with exact locations. Handles decimal,
hex, binary and octal integers with `_` separators, floats with exponents,
string escapes including `\xHH`, line comments and non-nesting block comments,
and reports invalid characters with a location. Keywords are matched by
length and bytes, not by scanning a table.

## Parser

Recursive descent with precedence climbing for binary operators. Notable
rules:

- postfix chain: calls, indexing, slices `a[b..c]`, field access, `as` casts
  and struct literals;
- struct literals are disabled in `if`/`while` conditions and `for` bounds
  (the `no_struct_lit` flag), so `if flag {` parses as a body rather than a
  literal;
- `defer` accepts an expression statement, an assignment, a compound
  assignment or a block;
- `extern fn ...;` parses, and semantic analysis rejects it outside the
  standard library;
- error recovery resynchronizes at statement and declaration boundaries, so
  several errors are reported per run.

Identifiers are interned while parsing, so repeated names share one string.

## Modules

`import name;` resolves to an already-loaded module, then
`<std>/name/name.zag`, then `<dir of importer>/name.zag`. Loading a module
recursively loads its imports. A module imported while it is still loading is
a circular import: it produces a warning and is tolerated, because all
declarations are registered before any body is checked.

## Semantic analysis

1. **Registration.** Every function (qualified as `module.name`) and struct is
   registered; duplicates are errors.
2. **Type resolution.** Named types resolve to struct declarations; unknown
   types and self-containing structs are errors.
3. **Body checking.** Scope stack, declaration and initialization rules,
   expression typing with literal adaptation, lvalue and mutability analysis,
   `unsafe` tracking, loop context for `break`/`continue`, return-path
   completeness, and the ownership/borrow checks described in
   [memory](../language/memory.md).

Results are stored on the AST (`e->type`, `e->sym`, `e->fn`, resolved fields),
so later stages do not repeat lookups.

## ZIR

Zag's own IR, independent of LLVM: typed virtual values, address-based
loads and stores, and basic blocks.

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

- Values (`ZVal`) are instruction results; locals (`ZLocal`) are slots.
- Addressing flows through pointer values: `localaddr`, `fieldaddr`,
  `indexaddr` (carrying the static length for the bounds check) or raw
  pointers.
- Short-circuit `&&`/`||`, loops and bounds checks become explicit blocks.
- `defer` is lowered by copying the deferred statements onto every exit path.
- `zag emit-zir` prints this form; the format is a debug aid and may change.

## LLVM backend

Uses the LLVM C API only (opaque pointers, `LLVMBuild*2` calls).

| Concern | API |
| --- | --- |
| Context / module | `LLVMContextCreate`, `LLVMModuleCreateWithNameInContext` |
| Types | `LLVMIntTypeInContext`, `LLVMDoubleTypeInContext`, `LLVMStructTypeInContext`, `LLVMStructCreateNamed` + `LLVMStructSetBody`, `LLVMArrayType2`, `LLVMPointerTypeInContext` |
| IR | `LLVMBuildAdd/Sub/Mul/SDiv/...`, `LLVMBuildICmp/FCmp`, `LLVMBuildCall2`, `LLVMBuildLoad2`, `LLVMBuildStore`, `LLVMBuildGEP2`, `LLVMBuildStructGEP2`, `LLVMBuildExtractValue`, `LLVMBuildInsertValue` |
| Constants | `LLVMConstInt`, `LLVMConstReal`, `LLVMConstStringInContext2`, `LLVMConstGEP2` |
| Target | `LLVMInitializeX86*`, `LLVMInitializeAArch64*`, `LLVMGetTargetFromTriple`, `LLVMCreateTargetMachine`, `LLVMCreateTargetDataLayout` |
| Verify | `LLVMVerifyFunction`, `LLVMVerifyModule` |
| Optimize | `LLVMRunPasses` with `default<O1/O2/O3>` and `LLVMPassBuilderOptions` |
| Emit | `LLVMTargetMachineEmitToFile` (`LLVMObjectFile`) |
| Layout | `LLVMABISizeOfType`, `LLVMABIAlignmentOfType` |

Two facts that matter with LLVM 19 opaque pointers:

1. `LLVMTypeOf(function)` returns a *pointer* type, so call sites carry the
   function type explicitly. Function types are context-uniqued, so deriving
   them is free.
2. Void calls must stay unnamed (`%x = call void ...` is invalid IR).

Lowering decisions:

- `bool` is `i8` in memory and registers; comparisons produce `i1` and are
  zero-extended immediately.
- `str` is `{ ptr, i64 }`; literals are private globals with a trailing NUL
  that is not part of the length.
- Arithmetic emits no `nsw`/`nuw` flags, so integer overflow wraps. Shift
  counts are masked. Division by zero traps at runtime and is rejected at
  compile time for literal divisors.
- Bounds checks zero/sign-extend the index to `i64` and compare it unsigned
  against the static length; failure branches to a call of
  `zag_bounds_fail(file, line, len, idx)` followed by `unreachable`.
- Slicing lowers to extract, pointer add and the same checks, calling
  `zag_slice_fail` on failure.
- String concatenation calls `zag_str_concat(a, alen, b, blen)`; the result
  length is `alen + blen`, so no out-parameter slot is needed. When ZIR marks
  the left operand as owned (`ownset`, emitted for `s = s + x`),
  `zag_str_concat_owned` is called instead and grows the buffer with
  `realloc`.
- Runtime helpers are declared with `nounwind`, `nocapture` on their pointer
  parameters and `noreturn` for trap functions, so LLVM can keep out
  parameters in registers.
- Two-phase function lowering: every function is declared before any body is
  lowered, so forward and mutual references resolve.
- `alloc(T, n)` computes `n * ABISize(T)` at runtime with `ABIAlign(T)` from
  the target data layout.
- `platform.os()` and `platform.arch()` are compile-time constants derived
  from the target triple.

## Optimizer and verification

`-O0` runs no passes. `-O1`, `-O2` and `-O3` run `default<O1..O3>`. The module
is verified once after lowering; per-pass verification is available with
`ZAG_VERIFY_IR=1` and is off by default because it costs more than the passes
themselves on large modules.

## Object emission and linking

The target machine emits the object for the triple given by `--target` or the
host default, with that machine's data layout. Linking uses the host C driver
(`cc`, `gcc` or `clang`, overridable with `ZAG_CC`):

- the runtime C sources are compiled **once** into a content-addressed cache
  directory (`$XDG_CACHE_HOME/zag/rt` or `~/.cache/zag/rt`) and reused on
  later links; the cache key covers the runtime sources, the driver and the
  compiler version, and `ZAG_NO_RT_CACHE=1` disables it;
- the driver is invoked directly with an argument vector, without a shell;
- a failed link prints the full command line in the diagnostic.

Cross builds need a driver that can target the requested triple; see
[cross-compilation](cross-compilation.md).

## Incremental checking

`compiler/incremental` and `compiler/cache` implement `zag check`: a
content-hashed, per-module interface and body cache plus a whole-program
manifest. See [incremental compilation](incremental-compilation.md).

## Testing

- `tests/unit/` — CTest binaries for the lexer, parser, semantic analyzer and
  code generator.
- `tests/integration/` — `.zag` programs with `.zag.out` expected output and
  optional `.zag.code` expected exit status; run by `zag test` and CTest.
- `tests/incremental/` — Python suite for cache behaviour and ownership
  diagnostics.
- `tests/benchmarks/` — C/Zag runtime pairs and synthetic project scaling.
