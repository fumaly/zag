# Changelog

All notable changes to the Zag language and compiler are documented here.
Zag uses a sequential three-component version scheme (v0.0.1, v0.0.2, ...);
the final component increments every release and the scheme never jumps.

## v0.0.6 — 2027-01-02

Performance and self-hosting release. The C11 compiler stays Stage 0 and keeps
the LLVM C API backend. The parser is now written in Zag, the front end is
faster and uses about half the memory, and the incremental cache no longer
creates one file per module.

Headline, same machine and scripts: at 1 M lines a cold `zag check` fell from
519 ms / 259 MB to 362 ms / 118 MB (−30 % time, −54 % peak RSS); at 3.6 M lines
from 2150 ms / 1054 MB to 1477 ms / 477 MB (−31 % time, −55 % peak RSS). Warm
no-op checks and body edits are unchanged within noise (13.9 ms each at 1 M
lines).

### Self-hosting

- Ported the parser to Zag: `compiler/selfhost/parser.zag` (1,275 lines) covers
  the full grammar — imports, function and struct declarations, parameters and
  return types, `let`/`var`, arrays and array literals, if/else/while/for,
  return/break/continue, calls, field access, indexing, casts, struct literals,
  unary and binary operators with precedence, and every literal form — plus
  parser diagnostics and error recovery.
- Added `compiler/selfhost/ast.zag`: an index-addressed node pool (`i32` node
  handles, children in a separate array, `(koff, nkids)` ranges, source
  positions per node, one `pool_free`) with a deterministic dump format.
- Added `compiler/selfhost/parser_driver.zag` and
  `tests/differential/ast_ref.c`: the Zag parser and the C parser now emit the
  same normalized AST plus the same diagnostic stream.
- Added `tests/differential/parser_diff.py`: corpus, 33 hand-written edge cases
  and deterministic fuzz inputs; compares AST shape, diagnostics, positions and
  recovery. Result: 3045/3045 inputs identical with `--fuzz 3000` (88 in CTest).
- Reorganised the Stage 1 sources to `compiler/selfhost/{lexer,ast,parser,
  lexer_driver,parser_driver}.zag`; `scripts/bootstrap.sh` now builds both Zag
  drivers with Stage 0 and runs both differential suites.
- The lexer differential suite: 3032/3032 inputs identical with `--fuzz 3000`
  (95 in CTest).
- Still no Stage 2 and no self-hosting claim: checking, ZIR, code generation,
  linking and the CLI run in C.

### Language

- Struct names are scoped to their module. A module's structs resolve by their
  unqualified name inside that module, two modules may declare the same struct
  name, and the qualified form `module.Type` is accepted wherever a type is
  written (signatures, `let`, `alloc(module.Type, n)`,
  `memory.size_of(module.Type)`). Previously a duplicate struct name across
  modules was a hard error, which made a multi-module front end impossible.
- Struct types are encoded by qualified name in cached interfaces, so two
  modules with the same struct name no longer produce identical interface
  hashes.
- Fixed a crash: a field access on a named type that failed to resolve now
  reports `unresolved struct type` instead of dereferencing a null struct
  declaration.
- No other language or standard-library change; every v0.0.5 program checks and
  builds unchanged.

### Compiler speed

- Cache writes are sharded: entries are buffered per shard and 64 shard files
  (`s000.zic` … `s063.zic`) are rewritten once per run instead of one file per
  module. The write phase at 3.6 M lines fell from 553 ms to 98 ms, and at 1 M
  lines from 129 ms to 24 ms. Lookups read only the entry range they need from
  a per-shard index built once per run.
- Parsing is two-phase by default: pass one parses declarations and records
  where each body starts, pass two re-lexes one module at a time and parses
  only that module's bodies, releasing the arena immediately. The second lex
  pass is cheaper than holding every body AST.
- Variable lookup in semantic analysis searches scopes linearly over the
  interned names already stored for the ownership pass (pointer compare first)
  and builds a hash table only for scopes with more than 24 variables;
  call-site shadow hints are computed lazily.
- The per-module lexer arena is rewound instead of created and destroyed, and
  the incremental driver reuses one scratch arena for per-module file reads.
- `zag check --stats` reports invalidations separately from rebuilds:
  `invalidations: N (own source changed A, dependents of changed interfaces B),
  rebuilt M`. A private body edit reports `A=1, B=0`; a public interface change
  reports `A=0, B=<dependents>`; a warm no-op reports zeros. The incremental
  test suite asserts all three.
- `read_entire_file_hashed` accepts a null hash out-parameter, so callers that
  do not need the digest no longer pay for it.

### Memory

- Peak RSS at 3.6 M lines cold: 1054 MB → 477 MB (−55 %); at 1 M lines
  259 MB → 118 MB (−54 %); at 100k lines 27 MB → 13 MB. Memory per line of
  source is now 0.48 KB at 1 M lines and 0.79 KB at 3.6 M.
- `--low-memory` behaviour is the default. `--fast-memory` restores the
  single-pass parser; on the reference machine it is not faster (370 ms versus
  367 ms at 1 M lines, 1527 versus 1443 ms at 3.6 M) and uses about twice the
  peak RSS (238 versus 118 MB, 987 versus 477 MB), so it exists for callers
  that re-check modules in one process, not for speed.
- Warm no-op checks cost 10–11 MB instead of 12–13 MB: the shard index
  replaces one cached file per module.
- On-disk cache is bounded: at most 64 shards, each compacted once it grows
  past 8 MiB.

### Runtime

- No code-generation change. Runtime benchmarks are at parity with v0.0.5
  within measurement resolution: integer 43 ms, float 37, `fib(32)` 8, calls 2,
  arrays 13, strings 3, alloc 11; C at `-O2` on the same machine is 53, 37, 5,
  2, 13, 2, 9. Hello-world executable size is unchanged at 18,568 bytes.

### Testing

- New `zag_selfhost_parser` CTest suite (differential parser test) and the
  extended `zag_integration` suite now includes module struct namespacing with
  duplicate `Item` definitions, qualified `let` annotations, `alloc` and
  `memory.size_of`.
- Full suite: 12 CTest tests, all passing in Release and Debug.
- ASan/UBSan clean on the unit tests, both differential drivers and the
  integration suite; `check` on the 100k-line project is clean under ASan.
  The ASan-built C references are also clean on 400 random inputs each, and the
  differential suites ran at `--fuzz 3000` (3032 and 3045 inputs identical).
- Standard-library discovery no longer depends on the binary's location: when
  `ZAG_STD_DIR` is unset and the exe-relative candidates miss, the compiler
  walks up from the root source file looking for a tree with `core/core.zag`.

### Fixed (Zag lexer, found by differential fuzzing)

- An unterminated block comment that reaches EOF exactly at a line start
  reported column 0 instead of column 1; `prev_col` now clamps to the line
  start the way Stage 0 does.
- Diagnostics raised inside a string that spans lines through `\` + newline
  (`unknown escape`, `unterminated string`) reported the string's first line
  instead of the line the error is on. `lex_string` now reports the current
  line, matching Stage 0.
- A truncated `\x` escape at EOF (`"\x`, `"\x4`) consumed one byte past the
  source and aborted the driver with `invalid slice bounds: [0..5]`. The token
  text is now clamped to the source length and the two diagnostics Stage 0
  emits are produced; the input is a regression case in both suites.
- Stage 0 behaviour is unchanged in all three cases; only the Zag lexer moved.
  The fixes are covered by `block_comment_eof_line`, `string_escape_newline`
  and `truncated_hex_escape` in `tests/differential/{lexer,parser}_diff.py`.

### Compatibility

- Cache format bumped from 5 to 6; older caches are ignored and rebuilt
  automatically. Source compatibility is unchanged, with the exception that a
  program that relied on duplicate struct names being rejected now compiles.
- `--low-memory` and `--fast-memory` both accepted; the default changed.
- Cold-path memory is 55 % lower; warm-path memory is 2 MB lower.

## v0.0.5 — 2026-12-31

Performance and bootstrap release. The C11 compiler stays Stage 0 and keeps
the LLVM C API backend. The language surface is unchanged; the only new
standard-library functions are `io.read_all` and `strings.byte_at`, and the
version adds no breaking syntax or semantic change.

Headline, same machine and scripts: at 1 M lines a cold `zag check` fell from
700 ms / 289 MB to 571 ms / 260 MB, a warm no-op check from 19 ms to 13.3 ms,
and a body edit from 19.2 ms to 13.3 ms. At 3.6 M lines cold checking fell from
2.77 s / 1167 MB to 2.37 s / 1055 MB and warm checking from 75 ms to 52 ms.

### Self-hosting foundation

- Added Stage 1 layout under `compiler/selfhost/`; Stage 0 remains the trusted
  compiler and every command still runs through it.
- Ported the lexer to Zag: `compiler/selfhost/lexer/lexer.zag` defines token
  records, source positions, byte/scanner utilities, keyword and operator
  recognition, numeric scanning, string escape validation and lexer
  diagnostics. `driver.zag` reads stdin and emits a canonical token stream.
- Added `tests/differential/lexer_diff.py`, which builds the Zag driver with
  Stage 0 and compares it with `tests/bootstrap/lexer_ref.c`. v0.0.5 result:
  532/532 inputs identical (32 fixed/edge/corpus inputs plus 500 deterministic
  fuzz inputs) for token kinds, lines, columns, raw source text and diagnostic
  codes/positions.
- Added `docs/compiler/self-hosting.md` with the Stage 0/1/2 architecture,
  build and test commands, the planned C ABI boundary, missing language
  capabilities, and explicit limits. This release does **not** claim Stage 2 or
  self-hosting: only the lexer is written in Zag.

### Compiler speed

- Source loading now reads and hashes in one pass (`read_entire_file_hashed`),
  removing the second traversal of every file. At 1 M lines, read+hash fell
  from 50 ms to 35 ms; at 3.6 M lines from ~190 ms to 133 ms.
- The incremental warm path stores a `FileSig` (size, mtime/ctime ns,
  inode on POSIX; last-write/change time and file index on Windows) per entry
  and skips re-hashing unchanged files, while still re-resolving
  every import with a stat so a new file cannot shadow a dependency.
  `ZAG_STRICT_HASH=1` forces full content hashing. Cache format is 5.
- Cached interface bytes are reused directly on a hit instead of re-encoded,
  and a body arena is released as soon as a module's body is checked.
- The lexer tracks `line_start` instead of scanning a line for every column;
  `skip_trivia` skips 8-byte and 4-byte space words on the indentation path.
- `zag_hash_name` hashes short identifiers a word at a time with the existing
  avalanche; the parser keeps a 64-entry intern cache.
- Release builds use LTO by default (`-DZAG_LTO=OFF` disables it). This lowered
  body-check and total time by roughly 2–10 % in local measurements.
- Module-local unqualified function calls now resolve inside imported modules.
  Previously a module had to qualify calls to its own helpers; this blocked
  writing real components in Zag.

Phase timings at 1 M lines (median, `--clear-cache --timings`): total
655 → 557 ms, hash 50 → 35, lex 80 → 49, parse 154 → 148, body 93 → 64,
cache write 117 → 95. At 3.6 M lines: total ~2.8 s → 2.33 s, hash 203 → 133,
body 385 → 265, write 515 → 413.

### Memory

- `zag check --low-memory` keeps declarations and interfaces only, reparses
  each module body while checking, and trims the allocator periodically. At
  3.6 M lines it lowers peak RSS from 1053 MB to 535 MB (+13 % time); at 1 M
  lines from 259 MB to 132 MB (+30 % time).
- Peak RSS for a normal cold check is 259 MB at 1 M lines and 1055 MB at
  3.6 M lines; a warm check is 12 MB.

### Runtime

- No code-generation change. Runtime benchmarks are at parity with v0.0.4
  within run-to-run noise: integer 43 vs 44 ms, float 38 vs 38, calls 2 vs 2,
  arrays 12 vs 13, strings 3 vs 3, alloc 11 vs 11; recursive `fib(32)` remains
  7 ms against C's 5 ms.
- Added `zag_io_read_all` and `zag_strings_byte_at` to the C runtime for the
  self-hosted lexer. Both are ordinary runtime helpers and are not called by
  generated code unless a program uses them.

### Compatibility

- Cache format bumped from 4 to 5. Older caches are ignored and rebuilt
  automatically; source compatibility is unchanged.
- All 8 pre-existing CTest suites pass, plus new hash, perf-guard and
  differential suites (11 CTest tests in total).
- Executable size for hello world: 18,432 → 18,560 bytes (LTO/code layout,
  +0.7 %). Cache size at 1 M lines: 6.07 MB → 6.16 MB (+1.5 %, from the stored
  file signature) while warm checking became 1.43× faster and cold checking
  1.20× faster.

## v0.0.4 — 2026-12-31

Performance and memory release. The compiler stays C11 and keeps the LLVM C
API backend; the v0.0.3 language surface, diagnostics and CLI are unchanged, so
every v0.0.1-v0.0.3 program checks and builds without edits.

Headline: on the 1 M-line synthetic project a cold `zag check` went from
0.91 s / 438 MB to 0.69 s / 289 MB, and a warm no-op check from 33 ms /
49 MB to 19 ms / 12 MB. LLVM is now loaded on first use instead of at process
start, which removes ~38 MB of resident memory and ~13 ms from every command
that does not generate code (`version`, `check`, `fmt`, `emit-zir`).

### Compiler memory

- Expression nodes are 64 bytes instead of 128 and statements 64 instead of
  80: the union payload was folded into the node, the `for` loop location moved
  into the existing symbol slot, and the duplicated `Expr.type`/`Expr.sym`
  fields collapsed into one resolved-symbol field.
- Tokens are 48 bytes instead of 72: literals share one `uint64` value slot
  with its own length instead of a `char*` per literal, and punctuation no
  longer copies its source text.
- The lexer produces tokens that *point into* the source buffer instead of
  copying every identifier, keyword and literal into the arena.
- The parser has separate declaration and body arenas and exposes
  `parse_tokens_with_body_arena()`, so a module's statement/expression arena
  can be released once its body has been checked.
- The parser pre-sizes the token list from the source length, so a large
  module no longer reallocates and copies it a dozen times.
- LLVM is loaded with `dlopen`/`dlsym` on first use (`compiler/llvm/llvm_dyn.c`,
  115 entry points via an X-macro) and the process exits without ever mapping
  it for check-only commands. The path `llvm-config` reported is tried before
  the bare soname, so Homebrew and other non-standard prefixes resolve
  without `DYLD_LIBRARY_PATH`; `ZAG_LLVM_LIB` overrides both.

### Compiler speed

- `zag check` on 1 M lines: 0.91 s → 0.69 s cold (-24 %), 33 ms → 19 ms warm
  (-43 %). On 3.6 M lines: 3.72 s → 2.77 s cold (-26 %), cache write phase
  884 ms → 477 ms.
- Cache entries are written with one `open`/`write`/`close` instead of
  `fopen`/`fwrite`/`fclose` + `rename`; entries are self-validating, so a torn
  write is detected on read and recomputed (the manifest keeps its atomic
  rename). The cache directory is created once per run instead of once per
  module.
- Lexer: 256-entry character classification table, inlined identifier/digit
  scanning, and a hand-written number parser replacing `strtoull` and a
  temporary string buffer.
- Owned-variable bookkeeping in the ownership pass clears only the variables
  actually borrowed in a statement instead of walking every scope.
- Type names (`i32`, `f64`, ...) resolve through a first-byte switch instead of
  a chain of fifteen `strcmp` calls.

### Profiling

- `zag build --stats` / `--timings` / `--profile` print a per-stage table
  (lex, parse, resolve, zir, llvm ir, llvm opt, object emit, link), peak RSS,
  arena bytes, chunk and allocation counts, and the executable size.
- `zag check --stats` reports peak RSS and arena usage next to the cache
  counters and phase timings, and splits the load phase into `lex`, `parse`
  and `module` so the front end can be read stage by stage.

### Fixed

- Windows and macOS builds: the lazy loader no longer defines its stubs twice
  (the header already provides them), `--stats` reports the executable size
  without POSIX `struct stat`, peak RSS uses `mach_task_basic_info` on macOS
  (`_POSIX_C_SOURCE` hides `ru_maxrss`), and `psapi` is linked on Windows.
- The lazy loader finds LLVM where distributions put it: the object CMake
  discovered is tried first, then versioned names, then a scan of the
  configured LLVM libdir for `libLLVM-<version>.so*` / `libLLVM.dylib`.

- LeakSanitizer found two leaks that the arena model did not cover: the
  per-function semantic scratch arena (`Sem.scratch`) was never released, and
  each hashing worker's thread-local 64 KB file buffer stayed allocated after
  the worker exited. Both are freed now; the whole test suite runs clean under
  `ASan`+`UBSan` with `detect_leaks=1`, as do `check --clear-cache`,
  `check` and `build` on a 100k-line project.
- Lexer number scanning skipped the first digit of a literal that started a
  token, so `123` lexed as `23`. Caught by the unit tests, fixed, covered by
  `tests/unit/test_lexer.c`.

### Unchanged

- Language surface, diagnostics, cache format and CLI flags are compatible with
  v0.0.3. The cache tag includes the version, so v0.0.3 caches are misses.

## v0.0.3 — 2026-12-30

Performance and clean-up release. The compiler stays C11 and keeps the LLVM C
API backend; source compatibility with v0.0.2 is preserved and all v0.0.1 and
v0.0.2 tests still pass.

### Compiler performance

- Cold `zag check` on large projects: 13-21 % faster (3.6 M lines: 4.44 s →
  3.69 s; 1 M lines: 1.12 s → 0.93 s) and 10-11 % lower peak memory
  (1.78 GB → 1.60 GB).
- Deep-chain body edit: 131 ms → 92 ms, because loading a cached interface no
  longer re-encodes and re-hashes it; the interface-bytes hash recorded in the
  entry is compared directly.
- Lexer: keywords are matched by length and bytes instead of a linear scan of
  a keyword table.
- Semantic analysis: symbol insertion into module and local tables uses a
  single hash lookup (`strmap_get_or_insert`), and qualified names are built
  with `arena_concat3` instead of `vsnprintf` into an arena.
- Cache: interface encoding writes bytes directly into the buffer instead of
  copying through `sb_putn`; encoding scratch is released per module instead of
  being retained for the whole cold check.
- Source hashing reads to EOF instead of `stat`-ing first (one fewer syscall
  per file) and reuses one thread-local buffer per worker.

### Build performance

- `LLVMPassBuilderOptionsSetVerifyEach` is now opt-in (`ZAG_VERIFY_IR=1`). It
  cost 19x the pass time itself on a 30k-line project and verified nothing that
  the single post-lowering `LLVMVerifyModule` does not already catch.
- Runtime C sources are compiled once and cached in a content-addressed
  directory (`$XDG_CACHE_HOME/zag/rt`), keyed by runtime sources, C driver and
  compiler version. `zag build` of hello world: 217 ms → 45 ms.
- The linker driver runs from an argument vector instead of a shell string.
- The compiler sources are compiled once instead of twice: `zag` builds only
  `main.c` and links `zagcore`, which the unit tests use. Clean build of the
  compiler: 3.65 s -> 2.12 s on 4 cores.
- Runtime string concatenation lost its out-parameter: `zag_str_concat` returns
  `{ptr, len}`, so the append loop no longer keeps a spill slot.
- Runtime helpers carry `nounwind`, `nocapture` and `noreturn` attributes.
- Runtime string append 4 ms → 3 ms (100k appends); all other runtime
  benchmarks unchanged.

### Repository

- Documentation consolidated into `docs/getting-started.md`, `docs/cli.md`,
  `docs/standard-library.md`, `docs/benchmarks.md`, `docs/language/` and
  `docs/compiler/`. Ten overlapping files removed; the remaining pages are
  checked against the implementation.
- README rewritten: what Zag is and is not, honest capability list, verified
  performance numbers, platform status.
- `tests/benchmarks/scale.py` reports minimum-of-3, adds a body-edit column,
  and documents its methodology.

### Fixed

- A function whose `if`/`else if`/`else` chain returns on every branch produced
  invalid LLVM IR (`ret void` in a non-void function) and failed verification
  with `the program is malformed`. Unreachable blocks now lower to
  `unreachable`. Regression test: `tests/integration/else_if_return.zag`.
- `zag build -o /abs/path/app` used to prepend the output directory and fail in
  the linker with `.//abs/path/app`. A `-o` value containing a directory is now
  used as written, and missing parent directories are created.
- `len` accepts fixed-size arrays as well as `str`, yielding the element count
  at compile time. Regression test: `tests/integration/len_array.zag`.
- `zag test` on Windows ran every test through `cmd /c` with a redirect; `cmd`
  strips the first and last quote of a line that starts with one, so it tried
  to run `prog" > "out` and every test failed with `The filename, directory
  name, or volume label syntax is incorrect`. The redirect command is wrapped
  in one more pair of quotes so the inner quoting survives.
- Runtime-cache scratch directories (`<key>.tmp-<pid>`) were never deleted on
  Windows, where the cleanup was a no-op. Cleanup now deletes the known object
  names and works the same on every platform.

### AI agent skill

- Added `skills/zag/`: an Agent Skill with `SKILL.md` and reference files for
  the language, standard library, compiler usage, diagnostics and worked
  examples.
- `skills/zag/validate.py` checks the frontmatter, the referenced files, and
  compiles and runs every example in the skill against the built compiler.

### Unchanged

- Language surface, diagnostics format, cache format and CLI flags are
  compatible with v0.0.2. The cache tag changes (it includes the version), so
  caches written by v0.0.2 are misses, not stale hits.

## v0.0.2 — 2026-12-29

Performance and safety release. The compiler stays C11 and keeps the LLVM C
API backend. Source compatibility with v0.0.1 is preserved; `unsafe` remains
the escape hatch.

### Incremental checking

- Added `compiler/incremental/` and `compiler/cache/`: a persistent,
  content-hashed cache with one entry per module and a whole-program manifest.
- `zag check` now reuses parsed interfaces and type-check results. A no-op
  check replays the manifest without loading any module.
- Fine-grained invalidation: body edits recheck one module; public interface
  changes invalidate dependents; import changes rebuild the dependency graph.
- Cache entries carry a compiler/format/ownership tag and a checksum. Corrupt,
  stale, or mismatched entries are misses, never accepted data.
- New CLI options: `--no-cache`, `--clear-cache`, `--stats`, `--timings`,
  `--why`, `--jobs N`, `--cache-dir`, `--no-ownership`.
- Measured warm no-op on a 3.6 M-line synthetic project: 37-98 ms; cold:
  4.44 s and 1.78 GB. Deep-chain local edit: 398 ms (documented bottleneck).

### Memory safety

- Added an intraprocedural ownership/borrow analysis: use after free, double
  free, use after move, returned references to locals, conflicting `&mut`
  borrows, and leak warnings.
- `unsafe` blocks suppress the checks, preserving v0.0.1 behavior for
  manually reasoned pointer code.
- Added `tests/incremental/incremental_test.py` covering ownership rules,
  cache hits/misses, corruption recovery, and string growth.

### Runtime and code generation

- Fixed quadratic string appends. `s = s + x` is marked as an owned append in
  the AST/ZIR (`ownset`), and the LLVM backend calls
  `zag_str_concat_owned`, which grows the buffer with `realloc`.
- `tests/benchmarks/strings.zag`: 2,916.9 ms / 4,773 MB (v0.0.1) →
  2.9 ms / 10 MB (v0.0.2). C with `realloc`: 1.11 ms.
- Fixed boolean argument conversion in the LLVM backend (`i1` → runtime
  `bool` representation).
- Updated the C benchmarks so the string comparison uses the same `realloc`
  strategy and the allocation loop cannot be optimized away.

### Testing and docs

- CTest now runs 6 suites: codegen, lexer, parser, semantic, integration,
  incremental.
- All suites pass natively and under ASan/UBSan (`detect_leaks=0`).
- New docs: `docs/INCREMENTAL.md`, `docs/CACHE.md`,
  `docs/MEMORY_SAFETY.md`; rewrote `docs/BENCHMARKS.md` with methodology,
  raw data, and explicit target-vs-measured status.

### Known limitations

- No incremental native build: `zag build`/`zag run` still compile and link
  from scratch.
- No compiler daemon.
- Ownership analysis is intraprocedural and module-local; it does not track
  parameters, struct fields, or globals.
- Deep import chains restore transitive interfaces on a local edit; this is
  the main remaining incremental-check bottleneck.
- Cold checks of multi-million-line projects still use about 0.5 KB per source
  line.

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
