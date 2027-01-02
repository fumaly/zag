# Using the zag compiler

## Getting a compiler

```sh
command -v zag && zag version
```

Typical output: `Zag v0.0.6 (LLVM 19.1.1)`.

If `zag` is missing and the Zag source tree is available:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
export PATH="$PWD/build:$PATH"
zag version
```

Requirements: C11 compiler, CMake 3.20+, LLVM 19 (or 16–19) with the C API
headers. The binary finds `std/` and `runtime/` at `../std` and `../runtime`
relative to itself, so a build-tree binary works without installing.
`ZAG_STD_DIR` and `ZAG_RUNTIME_DIR` override those paths. Linking needs a C
driver (`cc`); override with `ZAG_CC`.

## Commands

| Command | Use it for |
| --- | --- |
| `zag version` | confirm the compiler and LLVM version |
| `zag help` | full flag list |
| `zag init <name>` | create `<name>/main.zag` |
| `zag check <file.zag>` | type-check only; fastest feedback; uses the cache |
| `zag build [-O0..-O3] [-o name] <file.zag>` | produce a native executable |
| `zag run <file.zag>` | build in a temp dir and execute |
| `zag emit-ir <file.zag>` | inspect LLVM IR |
| `zag emit-zir <file.zag>` | inspect ZIR (debug format) |
| `zag fmt [--check] <file.zag>` | canonical formatting |
| `zag test [dir]` | run `.zag` + `.zag.out` integration tests |

Useful flags for `check`: `--no-cache`, `--clear-cache`, `--stats`,
`--timings`, `--why`, `--jobs N`, `--cache-dir DIR`, `--no-ownership`,
`--fast-memory` and `--low-memory`. `check --stats` also reports peak RSS and
arena bytes. `--low-memory` (the default since v0.0.6) parses each module body
only while that module is being checked, which halves peak memory;
`--fast-memory` keeps every body in memory and is only useful when one process
re-checks the same modules.

Useful flags for `build`: `-O0`..`-O3`, `--release` (=-O2), `-o name`,
`--out-dir DIR`, `--target TRIPLE`, `--emit-llvm`, `--emit-obj`, and
`--stats` / `--timings` / `--profile` for a per-stage timing table, peak RSS
and executable size.

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | success |
| 1 | compilation error; also `zag test` with failures |
| 2 | usage error (bad flag, wrong extension, missing file) |

`zag run` returns the program's own exit status. A Zag program that hits a
runtime check exits 1 (out-of-bounds index, invalid slice, `core.panic`) or 70
(allocation failure). Division by a runtime zero raises `SIGFPE` (status 136
in a shell).

## Diagnostic format

```
main.zag:4:18: error: variable 'b' declared as i64, initializer has type i32
  hint: use an explicit cast if the conversion is intended
```

`file:line:column: severity: message`, then an optional hint. At most 64
errors are reported per run.

Messages you will meet most often:

| Message | Meaning and fix |
| --- | --- |
| `unknown identifier 'x'` | not declared yet, or misspelled; declare before use |
| `variable 'b' declared as i64, initializer has type i32` | add `as i64` (or change the annotation) |
| `expected ';' after variable declaration, found 'return'` | missing semicolon |
| `function 'f' can reach the end without returning a i32 value` | every path must `return`; add an `else` that returns |
| `operator '+' is not defined for str` | `str + int`; only `str + str` |
| `module 'mod0' has no function 'f0'` | wrong module name, or the function is not declared |
| `double free of 'p'` | free once; use `defer free(p)` |
| `owned value 'p' is never freed` (warning) | add `free(p)` or `defer free(p)` |
| `argument 1 to 'f' has type i64, expected i32` | insert an explicit cast |
| `if condition must be bool` | compare: `if x != 0 {` |
| `cannot dereference a value outside an unsafe block` | wrap in `unsafe { ... }` |
| `this expression is not assignable` | assignment needs a mutable local or `mut` parameter |

Runtime diagnostics (stderr, exit 1):

```
zag: array index out of bounds: index 5, length 3 (at main.zag:3)
zag: invalid slice bounds: [2..9] (at main.zag:5)
zag: panic: fatal
zag: out of memory: allocation of 1048576 bytes failed   (exit 70)
```

## Incremental checking

`zag check` writes `.zag-cache/` next to the root source. Behaviour:

- No change: the previous result is replayed after hashing the sources.
- A function body edit: only that module is rechecked.
- A public signature or struct layout change: dependents are rechecked.
- `--clear-cache` starts cold; `--no-cache` disables reads and writes.
- The cache is a manifest plus 64 shard files (`s000.zic` ... `s063.zic`) that
  hold packed entries; deleting the directory is always safe.

`--stats` prints hits and misses, `--timings` phase times, `--why` the decision
for each module. Caches are per project directory and safe to delete.

`zag build` and `zag run` do not consult the check cache. They do reuse
compiled runtime objects from `$XDG_CACHE_HOME/zag/rt` (or `~/.cache/zag/rt`);
`ZAG_NO_RT_CACHE=1` disables that.

## Projects

There is no project file. A project is a directory:

```
app/
  main.zag        fn main() ...
  util.zag        importable as `import util;`
  model.zag
  .zag-cache/     created by `zag check`
```

Rules: `import util;` loads `util.zag` from the same directory as the
importing file; standard-library modules take precedence over local files of
the same name (do not name a module `math`, `strings`, `io`, `memory`,
`platform` or `core`). A file may contain only `import`, `struct` and `fn`
declarations.

## Optimization

- `-O0` is the default; use `-O2` (or `--release`) for shipped binaries.
- Generated code keeps bounds checks; the optimizer removes those it can
  prove unnecessary.
- `s = s + x` is compiled as an in-place append; `let t = s + x` allocates.

## Cross-compilation

`zag build --target aarch64-linux --emit-obj file.zag` emits an object for the
target from any host. Producing an executable also needs a linker and sysroot
for that target (`ZAG_CC`). Targets: `x86_64-linux`, `aarch64-linux`,
`x86_64-windows`, `aarch64-windows`, `x86_64-macos`, `aarch64-macos`.
