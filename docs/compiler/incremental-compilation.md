# Incremental compilation

`zag check <file.zag>` type-checks a project without generating code. It
persists interfaces and body results in a content-addressed cache, so repeated
checks only redo the work that a change requires. `zag build` and `zag run`
always run the full pipeline.

## Pipeline

```
manifest verification  ->  interface restore  ->  body checking  ->  write-back
  (hash every source)      (cache or parse)       (invalid only)    (atomic)
```

1. **Manifest verification.** The previous complete check leaves a manifest
   that records every source path, content hash, interface-bytes hash,
   imports, resolved dependency paths and diagnostics. On the next run every
   recorded file is hashed in parallel (`--jobs`). If all hashes match and the
   cache tag is current, the recorded result is replayed and no module is
   loaded.
2. **Interface restore.** If a file changed, the loader walks the import graph
   from the root file. Each module comes either from its cache entry
   (validated) or from parsing its source.
3. **Body checking.** Only modules whose body fingerprint is invalid are
   type-checked. Cached diagnostics are replayed for the rest.
4. **Write-back.** Still-valid interfaces and body results are written back
   atomically and the manifest is replaced atomically.

A one-function body edit takes the *local edit* path: only the changed module
is parsed and checked, its interface hash is compared with the recorded one,
and if they match, no dependent is touched. Measured cost is the manifest
verification (hashing the sources) plus one module parse.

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
| File deleted | The manifest no longer lists it; imports of it fail normally |
| Corrupt or foreign cache entry | Miss; the module is reparsed and the entry rewritten |
| Compiler version, cache format or ownership mode change | Cache tag changes; every entry is a miss |
| `--clear-cache` | The cache directory is emptied before the run |
| `--no-cache` | Reads and writes disabled: a cold check |

Validity is decided by content hashes, never by timestamps. A source with an
unchanged timestamp but different bytes is detected; a source whose timestamp
changed but whose bytes are identical still hits.

## Cache layout

The cache lives in `.zag-cache/` next to the root source file (`ZAG_CACHE_DIR`
or `--cache-dir` override it).

| File | Contents |
| --- | --- |
| `manifest.zic` | Root, tag, every source path, content hash, interface-bytes hash, imports, resolved dependency paths, diagnostics |
| `<path-hash>.zic` | One module: interface bytes, interface hashes, import list, body fingerprint, body diagnostics |

Entry layout (little-endian):

```
magic       u32   0x5A414743 ('ZAGC')
format      u32   cache format version
tag         str   "zag-<version>;fmt-<format>;own-<0|1>"
path        str
content     u64   hash of the source bytes
iface_hash  u64   Merkle hash: interface bytes + sorted import interface hashes
iface_bytes u64   hash of the interface bytes alone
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
analyzer. An unknown type in the blob rejects the entry and forces a reparse.

The body fingerprint combines the module's content hash, its interface hash,
the cache tag and a context hash of the loaded interfaces.

## Validation

An entry is used only when all of these hold:

1. magic, format, tag and trailing checksum are valid;
2. the stored content hash equals the current source hash;
3. the stored interface-bytes region hashes to the recorded
   `iface_bytes` value;
4. every import's current interface hash equals the stored import hash.

Any failure is a miss, and the module is parsed. `ZAG_CACHE_VERIFY=1` adds a
fifth check that re-encodes the decoded interface and compares it with the
recorded hash; it is slow (a full interface walk per dependency) and exists to
catch encoder/decoder drift in tests.

## Recovery

- Entries and the manifest are written to `<name>.tmp` and renamed into place,
  so a crash cannot leave a half-written file that is later accepted.
- A truncated or garbled entry fails the magic/checksum test and is ignored.
- A failed cache write increments a counter but does not fail the check.

## CLI

See [cli](../cli.md) for the `check` flags: `--no-cache`, `--clear-cache`,
`--stats`, `--timings`, `--why`, `--jobs`, `--cache-dir`, `--no-ownership`.

## Measured behaviour

Reference machine: AMD EPYC 9B14, 4 vCPUs, 16 GB RAM, Linux 6.8, LLVM 19.1.1,
release build. Numbers are the minimum of repeated runs; see
[benchmarks](../benchmarks.md) for methodology.

| Project | Cold | Warm no-op | Body edit |
| --- | --- | --- | --- |
| 1,000 lines (2 modules) | 15 ms | 13.5 ms | 13.8 ms |
| 10,000 lines (27 modules) | 23 ms | 13.5 ms | 14.2 ms |
| 100,000 lines (276 modules) | 104 ms | 17 ms | 17 ms |
| 1,000,000 lines (2,762 modules) | 0.93 s | 34 ms | 34 ms |
| 3,600,000 lines (2,253 modules) | 2.59 s | 33 ms | 33 ms |
| 3,600,000 lines (11,215 modules) | 3.69 s | 91 ms | 92 ms |

Warm checks and body edits are dominated by process startup (~13 ms) and by
hashing every source file (~5.7 µs per file, parallel). The work is
proportional to the number of files and bytes, not to a per-module cache
lookup, because a no-op never opens an entry.

## Known limitations

- **No incremental native build.** `zag build` reuses the compiled runtime
  objects but always reruns code generation and linking; the check cache is
  not consulted.
- **Whole-project recheck on interface change.** Body caching is per module,
  and one public interface change rechecks every dependent body. On large deep
  graphs this is close to a cold check.
- **Hash-based verification cost.** Every warm check reads and hashes all
  sources. This is what makes the content-hash guarantee hold; a stat-based
  fast path is not implemented.
- **Cold memory.** A cold check keeps the AST and semantic state of the whole
  project: 289 MB at 1 M lines and about 1.17 GB at 3.6 M lines. Warm checks
  stay near 12 MB. Body ASTs are parsed during the load phase and are not
  released per module, because every module's body has to be checked before
  the project is accepted.
- **Cache write cost.** A cold check writes one entry per module (3,125 files
  for 1 M lines, 515 ms including all encoding at 3.6 M lines). Entries are
  written with a single `open`/`write`/`close` without a temporary file; each
  entry ends with a checksum of its own bytes, so a torn write is detected on
  read and recomputed. The manifest, which cannot be recomputed from one file,
  keeps the atomic rename.
- **No daemon.** Each invocation is a fresh process; the CLI one-shot path is
  the supported path.
