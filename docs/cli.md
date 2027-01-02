# CLI reference

```
zag <command> [options] <file>
```

## Commands

| Command | Description |
| --- | --- |
| `zag version` | Print the compiler version and the LLVM version it links |
| `zag help` | Print usage |
| `zag init <name>` | Create `<name>/` with a `main.zag` that prints a greeting |
| `zag check <file.zag>` | Type-check only, using the incremental cache |
| `zag build [flags] <file.zag>` | Compile and link a native executable |
| `zag run <file.zag>` | Build into a temporary directory and execute |
| `zag emit-ir <file.zag>` | Print LLVM IR to stdout (no optimization) |
| `zag emit-zir <file.zag>` | Print the ZIR debug form to stdout |
| `zag test [directory]` | Compile and run every integration test in the directory |
| `zag fmt [--check] <file.zag>` | Rewrite the file in canonical style, or report if it differs |

The root file is the one named on the command line; modules it imports are
resolved relative to it (see [modules](language/modules.md)).

## Build flags

| Flag | Meaning |
| --- | --- |
| `-O0` (default) `-O1` `-O2` `-O3` | LLVM optimization level |
| `--release` | Alias for `-O2` |
| `--target <t>` | `x86_64-linux`, `aarch64-linux`, `x86_64-windows`, `aarch64-windows`, `x86_64-macos`, `aarch64-macos` or a full LLVM triple |
| `-o <name>` | Executable name (default: source file name without extension) |
| `--out-dir <dir>` | Output directory (default: the source directory) |
| `--emit-llvm` | Also write the `.ll` file next to the object |
| `--emit-obj` | Keep the object file |
| `--stats`, `--timings`, `--profile` | Print per-stage timings, peak memory and the executable size |

## Check flags

| Flag | Meaning |
| --- | --- |
| `--no-cache` | Disable cache reads and writes (a cold check) |
| `--clear-cache` | Empty the cache directory before checking |
| `--stats` | Print cache counters, module counts and peak memory |
| `--timings` | Print phase timings |
| `--why` | Explain the cache decision for each module |
| `--jobs N` | Hashing worker count (0 = automatic) |
| `--cache-dir <dir>` | Cache directory (default: `.zag-cache` next to the root file) |
| `--no-ownership` | Skip the ownership/borrow analysis |
| `--low-memory` | Two-phase parse: declarations first, each body re-parsed while it is checked. This is the default |
| `--fast-memory` | Single-pass parse: every body stays parsed (higher peak RSS, no second lex pass) |

`--stats` output looks like:

```
cache: 276 lookups, 274 hits, 2 misses, 0 corrupt, 2 writes (0 write errors)
modules: 276 loaded, 1 parsed, 274 interface hits, 0 body hits, 1 body misses
invalidations: 1 (own source changed 1, dependents of changed interfaces 0), rebuilt 1
manifest no-op hits: 0
source bytes hashed: 1720324
incremental: yes
memory: peak RSS 2.9 MB, arena 12.4 MB (48 chunks, 61042 allocations)
timings: total 17.24 ms (hash 15.90, load 0.82 [lex 0.41, parse 0.33, module 0.08], body 0.10, write 0.42, fallback 0.00)
```

`arena` is the total number of bytes handed out by the compiler's arenas
during the run, including the per-module scratch that is released again; peak
RSS is what the process actually held.

The invalidation line separates the two reasons a cached body is discarded:
the module's own source changed, or a dependency's interface changed and the
module has to be re-checked against it. `rebuilt` counts modules whose
declarations had to be re-parsed (a new module, or one whose interface bytes
changed); a rebuilt module is not counted as an invalidation because there was
no cached result to invalidate.

With the default two-phase parse, `load` covers reading and parsing declarations
and `body` covers parsing, checking and releasing each module body, so parse
work is split across the two phases.

`zag build --stats` prints the stage table instead:

```
stage timings (ms):
  lex                0.24
  parse              0.31
  resolve            0.28
  zir                0.42
  llvm ir            9.51
  llvm opt           4.02
  object emit        3.11
  link              38.40
  sum               56.29
memory: peak RSS 41.2 MB, arena 0.4 MB (3 chunks, 2198 allocations)
executable: /tmp/hello (18432 bytes)
```

`load` is the module load phase and is split into `lex`, `parse` and
`module` (module construction, registration, import resolution and interface
hashing). `fallback` is the time spent in a full recheck after the incremental
path detected an inconsistency; `incremental: no` means a full check produced
the result.

`--why` prints one decision per module, for example:

```
  mod17.zag: interface cached, body cached
  mod18.zag: interface cached, body needs checking
  mod19.zag: source changed or no cache entry
  mod20.zag: dependency interface changed; reparsed
```

The possible reasons are `interface cached`, `interface cached, body cached`,
`interface cached, body needs checking`, `source changed or no cache entry`,
`dependency interface changed; reparsed`, `cached interface unreadable;
reparsed` and `cached interface hash mismatch; reparsed`. A local body edit
adds one line at the end: `<n> changed file(s), <m> module interface(s)
loaded`.

## Environment

| Variable | Meaning |
| --- | --- |
| `ZAG_CC` | C driver used for linking (default: `cc`, then `gcc`, then `clang`) |
| `ZAG_RUNTIME_DIR` | Directory with the runtime C sources (default: `../runtime`) |
| `ZAG_STD_DIR` | Standard library directory (default: `../std`) |
| `ZAG_CACHE_DIR` | Check cache directory (default: `.zag-cache`) |
| `ZAG_RT_CACHE_DIR` | Cached runtime objects (default: `$XDG_CACHE_HOME/zag/rt`, else `~/.cache/zag/rt`) |
| `ZAG_NO_RT_CACHE=1` | Compile the runtime sources on every link |
| `ZAG_VERIFY_IR=1` | Verify the LLVM module after every pass (slow, for debugging) |
| `ZAG_CACHE_VERIFY=1` | Re-encode cached interfaces and compare hashes (slow, for tests) |
| `ZAG_STRICT_HASH=1` | Hash every source on a warm check instead of trusting file signatures |

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | Success |
| 1 | Compilation error, or `zag test` found a failing test |
| 2 | Usage error: bad flag, wrong file extension, missing or unreadable file |

`zag run` returns the exit status of the program it ran. `zag test` exits
non-zero if any test fails and prints a summary.

Zag programs themselves exit with 1 on an uncaught runtime trap
(out-of-bounds index, division by zero, `core.panic`) and 70 on allocation
failure.

## Diagnostics

```
$ zag check broken.zag
broken.zag:4:13: error: unknown identifier 'count'
  hint: check the spelling, or declare it before use
broken.zag:5:5: error: expected ';' after expression
$ echo $?
1
```

Diagnostics use `file:line:column: severity: message` with an optional
`hint:` line. At most 64 errors are reported per run, after which the compiler
prints `too many errors emitted (limit 64); stopping`.
