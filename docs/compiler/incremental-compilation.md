# Incremental compilation

`zag check <file.zag>` type-checks a project without generating code. It
persists interfaces and body results in a content-addressed cache, so repeated
checks only redo the work that a change requires. `zag build` and `zag run`
always run the full pipeline.

## Pipeline

```
manifest verification  ->  interface restore  ->  body checking  ->  write-back
  (signatures, hashes)     (cache or parse)       (invalid only)    (atomic)
```

1. **Manifest verification.** The previous complete check leaves a manifest
   that records every source path, content hash, file signature, interface
   hashes, imports, resolved dependency paths and diagnostics. On the next run
   every file's signature (size, mtime, ctime/change time, inode/file ID) is
   checked in parallel (`--jobs`). A matching signature reuses the recorded
   content hash; a
   different signature hashes the file. Every recorded import is also
   re-resolved with a stat, so a newly added file cannot silently shadow a
   dependency. If every hash matches and the cache tag is current, the
   recorded result is replayed and no module is loaded. `ZAG_STRICT_HASH=1`
   hashes every file regardless of signatures.
2. **Interface restore.** If a file changed, the loader walks the import graph
   from the root file. Each module comes either from its cache entry
   (validated) or from parsing its source.
3. **Body checking.** Only modules whose body fingerprint is invalid are
   type-checked. Cached diagnostics are replayed for the rest.
4. **Write-back.** Still-valid interfaces and body results are written back
   atomically and the manifest is replaced atomically.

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
| `--low-memory` | Interfaces remain cached; bodies are reparsed and released per module |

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
| `<path-hash>.zic` | One module: interface bytes, interface hashes, context hash, import list, body fingerprint, body diagnostics |

Entry layout (little-endian):

```
magic       u32   0x5A414743 ('ZAGC')
format      u32   cache format version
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
analyzer. An unknown type in the blob rejects the entry and forces a reparse.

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

## Recovery

- Entry files are written in place and end with a checksum, so a torn write is
  detected on read and recomputed. The manifest is written to
  `manifest.zic.tmp` and renamed into place.
- A truncated or garbled entry fails the magic/checksum test and is ignored.
- A failed cache write increments a counter but does not fail the check.

## CLI

See [cli](../cli.md) for the `check` flags: `--no-cache`, `--clear-cache`,
`--stats`, `--timings`, `--why`, `--jobs`, `--cache-dir`, `--no-ownership`,
`--low-memory`.

## Measured behaviour

Reference machine: AMD EPYC 9B14, 4 vCPUs, 16 GB RAM, Linux 6.8, LLVM 19.1.1,
release build, v0.0.5. Numbers are the minimum of three runs; see
[benchmarks](../benchmarks.md) for methodology.

| Project | Cold | Cold RSS | Warm no-op | Body edit |
| --- | --- | --- | --- | --- |
| 1,000 lines (2 modules) | 1.7 ms | 12 MB | 1.0 ms | 1.0 ms |
| 100,000 lines (276 modules) | 58 ms | 27 MB | 2.2 ms | 2.3 ms |
| 1,000,000 lines (2,762 modules) | 571 ms | 260 MB | 13.3 ms | 13.3 ms |
| 3,600,000 lines (11,215 modules) | 2.37 s | 1055 MB | 52 ms | 53 ms |
| 3,600,000 lines (2,253 modules) | 1.61 s | 1072 MB | 11 ms | 11 ms |

For comparison, v0.0.4 on the same machine: 1M lines 685 ms cold / 19.0 ms
warm / 19.2 ms edit; 3.6M lines 2.77 s / 75.3 ms / 75.6 ms.

Warm checks now cost one signature `stat` per file plus one `stat` per import;
the default run does not read source bytes at all when signatures match. That
is why the 3.6M warm check is 52 ms rather than 75 ms. With
`ZAG_STRICT_HASH=1` the warm check reads and hashes every source; it is slower
but useful for verifying cache correctness and for filesystems where metadata
is unreliable.

`--low-memory` keeps the same cache decisions but reparses each body when it is
checked. At 3.6M lines it peaks at 535 MB and takes 2.60 s cold instead of
2.30 s; at 1M lines it peaks at 132 MB and takes 746 ms instead of 573 ms.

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
- **Cold memory.** A cold check keeps the AST and semantic state of the whole
  project: 259 MB at 1 M lines and about 1.05 GB at 3.6 M lines. Warm checks
  stay near 12 MB. Body ASTs are parsed during the load phase and are not
  released per module, because every module's body has to be checked before
  the project is accepted. `--low-memory` trades time for a lower peak
  (535 MB at 3.6 M lines).
- **Cache write cost.** A cold check writes one entry per module (394 ms
  including all encoding at 3.6 M lines). Entries are written with a single
  `open`/`write`/`close` without a temporary file; each entry ends with a
  checksum of its own bytes, so a torn write is detected on read and
  recomputed. The manifest, which cannot be recomputed from one file, keeps the
  atomic rename.
- **No daemon.** Each invocation is a fresh process; the CLI one-shot path is
  the supported path.
