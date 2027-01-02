# Incremental compilation

`zag check <file.zag>` type-checks a project without generating code. It
persists interfaces and body results in a content-addressed cache, so repeated
checks only redo the work that a change requires. `zag build` and `zag run`
always run the full pipeline.

## Pipeline

```
manifest verification  ->  interface restore  ->  body checking  ->  write-back
  (signatures, hashes)     (cache or parse)       (invalid only)    (sharded)
```

1. **Manifest verification.** The previous complete check leaves a manifest
   that records every source path, content hash, file signature, interface
   hashes, imports, resolved dependency paths and diagnostics. On the next run
   every file's signature (size, mtime, ctime/change time, inode/file ID) is
   checked in parallel (`--jobs`). A matching signature reuses the recorded
   content hash; a different signature hashes the file. Every recorded import
   is also re-resolved with a stat, so a newly added file cannot silently
   shadow a dependency. If every hash matches and the cache tag is current, the
   recorded result is replayed and no module is loaded. `ZAG_STRICT_HASH=1`
   hashes every file regardless of signatures.
2. **Interface restore.** If a file changed, the loader walks the import graph
   from the root file. Each module comes either from its cache entry
   (validated) or from parsing its declaration header.
3. **Body checking.** Only modules whose body fingerprint is invalid are
   parsed and type-checked. Cached diagnostics are replayed for the rest.
4. **Write-back.** Still-valid interfaces and body results are appended to
   their shard and the shards and manifest are replaced atomically.

Parsing is two-phase. The load phase parses declarations only and skips over
function bodies by token balancing; the body phase re-lexes and parses one body
at a time, checks it, and releases that arena immediately. Nothing about the
cache format or the invalidation rules changes: the second phase is a way to
avoid holding every body AST at once.

A one-function body edit takes the *local edit* path: only the changed module
is parsed and checked, its interface hash is compared with the recorded one,
and if they match, no dependent is touched. Measured cost is the changed
file's hash plus one module parse.

A public interface change invalidates the import hashes of every dependent,
so their bodies are re-checked. On the 3.6 M-line chain this costs about as
much as a cold check (bodies dominate) with interfaces served from cache.

## Invalidation rules

| Change | Effect |
| --- | --- |
| No change | Manifest replay: no module loaded, no body checked |
| Function body edit (same signature) | Changed module rechecked; nothing else |
| Public signature or struct layout change | Dependents' bodies are rechecked |
| Import added or removed | That module's import list is rebuilt; dependents see a new interface hash |
| New file shadows an import | The module whose import now resolves elsewhere is invalidated and reparsed |
| File deleted | The manifest no longer lists it; imports of it fail normally |
| Same bytes, new timestamp | Signature differs, hash matches; still a hit |
| Corrupt or foreign cache entry | Miss; the module is reparsed and the entry rewritten |
| Compiler version, cache format or ownership mode change | Cache tag changes; every entry is a miss |
| `--clear-cache` | The cache directory is emptied before the run |
| `--no-cache` | Reads and writes disabled: a cold check |
| `--fast-memory` | Same decisions; bodies stay parsed instead of being re-parsed per module |

File identity is a fast path, content is the authority. If the signature
matches, the stored content hash is reused; if the signature differs, the file
is read and hashed, so a timestamp-only change with identical bytes still
hits. A rewrite changes ctime on POSIX and ChangeTime on Windows even when
mtime is restored, which is why the default catches same-size edits on both
platforms. `ZAG_STRICT_HASH=1` removes the
signature shortcut entirely and hashes every source; use it on filesystems with
coarse or unreliable timestamps, or when the strongest content guarantee is
required.

## Cache layout

The cache lives in `.zag-cache/` next to the root source file (`ZAG_CACHE_DIR`
or `--cache-dir` override it).

| File | Contents |
| --- | --- |
| `manifest.zic` | Root, tag, every source path, content hash, file signature, interface-bytes hash, imports, resolved dependency paths, diagnostics |
| `s000.zic` … `s063.zic` | Packed module entries, 64 shards chosen by path hash |

Entries are packed into shards rather than written one file per module. A file
per module costs about 35 µs on Linux (open, write, close plus directory and
inode work), which dominated a cold check on large projects; rewriting 64
shards costs about the same as writing the bytes once. The shard is chosen by
path hash, so a shard holds the entries of unrelated modules and a single-module
edit touches one shard. A shard is compacted (rewritten with one entry per
path) once it grows past 8 MiB, which bounds the on-disk cache to
64 × 8 MiB regardless of how many edits are made.

Within a shard, each entry is length-prefixed and the shard carries an index of
`path → (offset, length)`, so a lookup reads the index and then one entry, not
the whole shard.

Entry layout (little-endian):

```
magic       u32   0x5A414743 ('ZAGC')
format      u32   cache format version (6)
tag         str   "zag-<version>;fmt-<format>;own-<0|1>"
path        str
content     u64   hash of the source bytes
iface_hash  u64   Merkle hash: interface bytes + sorted import interface hashes
iface_bytes u64   hash of the interface bytes alone
context     u64   hash of the loaded dependency interfaces
body_valid  u8    body result may be reused
body_ok     u8    body had no errors
body_cap    u8    error cap reached (result not reusable)
body_fp     u64   body fingerprint
imports     u32 count, then name + interface hash per import
diagnostics u32 count, then kind/location/message/hint
iface_blob  u32 length + bytes
meta_blob   u32 length + bytes
checksum    u64   hash of everything above
```

The interface blob is a deterministic encoding of function signatures and
struct layouts, decoded against the types already registered in the semantic
analyzer. Struct types are encoded by their qualified name (`module.Type`), so
two modules may declare a struct with the same name without producing the same
interface hash. An unknown type in the blob rejects the entry and forces a
reparse.

The manifest stores four `u64` signature fields per module (`size`,
`mtime_ns`, `ctime_ns`, `inode`) after the content and interface hashes.

The body fingerprint combines the module's content hash, its interface hash,
the cache tag and a context hash of the loaded interfaces.

## Validation

An entry is used only when all of these hold:

1. magic, format, tag and trailing checksum are valid;
2. the stored content hash equals the current source hash (possibly reused
   from a matching file signature);
3. the stored interface-bytes region hashes to the recorded
   `iface_bytes` value;
4. every import's current interface hash equals the stored import hash;
5. the stored context hash equals the current loaded-interface context.

Any failure is a miss, and the module is parsed. `ZAG_CACHE_VERIFY=1` adds
another check that re-encodes the decoded interface and compares it with the
recorded hash; it is slow (a full interface walk per dependency) and exists to
catch encoder/decoder drift in tests.

## Profiling

`--stats` prints the counters the cache and loader keep for the run:

```
cache: 2763 lookups, 0 hits, 2763 misses, 0 corrupt, 2763 writes (0 write errors)
modules: 2763 loaded, 2763 parsed, 0 interface hits, 0 body hits, 2763 body misses
invalidations: 0 (own source changed 0, dependents of changed interfaces 0), rebuilt 2763
manifest no-op hits: 0
source bytes hashed: 15616148
incremental: yes
memory: peak RSS 115.6 MB, arena 781.4 MB (12868 chunks, 4174497 allocations)
timings: total 346.72 ms (hash 29.73, load 168.05 [lex 33.40, parse 31.51, module 16.96], body 155.12, write 23.01, fallback 0.00)
```

A warm no-op on the same project:

```
cache: 0 lookups, 0 hits, 0 misses, 0 corrupt, 0 writes (0 write errors)
modules: 2763 loaded, 0 parsed, 0 interface hits, 0 body hits, 0 body misses
invalidations: 0 (own source changed 0, dependents of changed interfaces 0), rebuilt 0
manifest no-op hits: 1
source bytes hashed: 0
memory: peak RSS 18.0 MB, arena 0.1 MB (3 chunks, 1980 allocations)
timings: total 13.9 ms (hash 13.5, load 0.00 [...], body 0.00, write 0.00, fallback 0.00)
```

The invalidation line separates the two ways a cached body is discarded. A
private body edit invalidates only that module (`own source changed 1`,
`dependents 0`); adding a function to a module invalidates every module whose
body was checked against its interface (`own source changed 0`, `dependents
276`). A module whose interface bytes changed has no cache entry to invalidate,
so it is counted as `rebuilt` instead. A cold run invalidates nothing: there is
no previous result to throw away.

`--why` explains the decision for each module (manifest hit, interface hit,
body hit, content change, import change, context change), which is the fastest
way to find out why a module was rebuilt.

## Recovery

- Each entry ends with a checksum, so a torn or garbled entry is detected on
  read, treated as a miss, and rewritten. A shard whose index does not parse is
  ignored as a whole and rewritten from the entries produced this run.
- The manifest is written to `manifest.zic.tmp` and renamed into place.
- A failed cache write increments a counter but does not fail the check.

## CLI

See [cli](../cli.md) for the `check` flags: `--no-cache`, `--clear-cache`,
`--stats`, `--timings`, `--why`, `--jobs`, `--cache-dir`, `--no-ownership`,
`--fast-memory`.

## Measured behaviour

Reference machine: AMD EPYC 9B14, 4 vCPUs, 16 GB RAM, Linux 6.8, LLVM 19.1.1,
release build, v0.0.6. Numbers are the median of three runs with an empty cache
before each cold run; see [benchmarks](../benchmarks.md) for methodology.

| Project | Cold | Cold RSS | Warm no-op | Body edit |
| --- | --- | --- | --- | --- |
| 1,000 lines (3 modules) | 1.9 ms | 10 MB | 1.0 ms | 1.4 ms |
| 100,000 lines (277 modules) | 42 ms | 13 MB | 3.1 ms | 3.2 ms |
| 1,000,000 lines (2,763 modules) | 362 ms | 118 MB | 13.9 ms | 13.9 ms |
| 3,600,000 lines (11,216 modules) | 1477 ms | 477 MB | 53 ms | 53 ms |
| 3,600,000 lines (2,254 modules) | 1218 ms | 464 MB | 12 ms | 17 ms |

For comparison, v0.0.5 on the same machine: 1M lines 519 ms cold / 259 MB /
14.2 ms warm / 14.3 ms edit; 3.6M lines 2150 ms / 1054 MB / 54 ms / 54 ms.

Warm checks cost one signature `stat` per file plus one `stat` per import; the
default run does not read source bytes at all when signatures match. That is
why the 3.6M warm check is 50 ms: it is 11,216 `stat` calls plus import
resolution, not compiler work. With `ZAG_STRICT_HASH=1` the warm check reads and
hashes every source; it is slower but useful for verifying cache correctness and
for filesystems where metadata is unreliable.

`--fast-memory` keeps every body parsed instead of re-parsing one at a time. On
the reference machine it is not faster (370 ms versus 367 ms at 1M lines) and
uses about twice the peak RSS (238 MB versus 118 MB), so the two-phase default
is both smaller and, at these sizes, no slower.

## Known limitations

- **No incremental native build.** `zag build` reuses the compiled runtime
  objects but always reruns code generation and linking; the check cache is
  not consulted.
- **Whole-project recheck on interface change.** Body caching is per module,
  and one public interface change rechecks every dependent body. On large deep
  graphs this is close to a cold check.
- **Metadata trust by default.** A matching size/mtime/ctime/inode signature
  reuses the stored hash without reading the file. `ZAG_STRICT_HASH=1` removes
  that shortcut. POSIX ctime makes a same-size, mtime-restored edit visible,
  but network or coarse-timestamp filesystems should use strict mode.
- **Cold memory is still whole-program.** Declarations of every module stay
  resident for the whole check (477 MB at 3.6 M lines, 118 MB at 1 M lines).
  Only bodies are released per module.
- **Warm-path memory.** A warm no-op holds the manifest and the shard index in
  one arena for the run: 10–11 MB, down from 12–13 MB in v0.0.5 because the
  index replaces one cached file per module.
- **Cache write cost.** A cold check writes at most 64 shard files plus the
  manifest: 98 ms including all encoding at 3.6 M lines, down from 553 ms when
  each module owned a file. Shards are rewritten in full, so a run that
  invalidates one module rewrites that module's whole shard (bounded by
  8 MiB).
- **No daemon.** Each invocation is a fresh process; the CLI one-shot path is
  the supported path.
