# Cache Architecture — v0.0.2

The cache is a persistent, content-addressed store under `.zag-cache/` next to
the root source file. It is used by `zag check` only.

## Files

| File | Purpose |
| --- | --- |
| `manifest.zic` | Whole-program snapshot: root, cache tag, every source path, content hash, interface-bytes hash, imports, cached diagnostics |
| `<path-hash>.zic` | One module entry: interface bytes, interface hashes, import list, body diagnostics, body fingerprint |

Entry names are hashes of the module path, so a module has at most one current
entry. Rewriting a module replaces its entry atomically. Stale entries for
deleted files are small and are removed by `--clear-cache`.

## Entry contents

Each entry is a little-endian byte stream:

```
magic       u32   0x5A414743 ('ZAGC')
format      u32   ZAG_CACHE_FORMAT (4 in v0.0.2)
tag         str   "zag-<version>;fmt-<format>;own-<0|1>"
path        str
content     u64   hash of the source bytes
iface_hash  u64   Merkle hash: interface bytes + sorted import hashes
iface_bytes u64   hash of interface bytes alone
body_valid  u8
body_ok     u8
body_cap    u8
body_fp     u64
imports     u32 count, then str name + u64 interface hash each
diagnostics u32 count, then kind/loc/message/hint each
iface_blob  u32 length + bytes
meta_blob   u32 length + bytes
checksum    u64   hash of everything above
```

The interface blob is a compact, deterministic encoding of function
signatures and struct layouts. It is decoded against the types already
registered in the semantic analyzer. If decoding references an unknown type,
the entry is rejected and the module is reparsed.

## Keys and invalidation

A lookup uses `(path, content_hash)`. The tag is part of the entry and is
checked on read. The tag includes:

- the compiler version (`0.0.2`),
- the cache format (`4`),
- whether ownership checking is enabled (`own-0` / `own-1`).

Changing any of these makes every old entry a miss. This is how a compiler
upgrade avoids reading incompatible data.

A cached interface is accepted only when:

1. the entry magic, format, tag, and checksum are valid;
2. the source content hash matches the lookup key;
3. the decoded interface re-encodes to the stored `iface_bytes` hash;
4. every import's current interface hash matches the stored import hash.

If any check fails, the entry counts as a miss (or `corrupt` for structural
damage) and the module is parsed. The compiler never accepts an entry it cannot
validate.

## Body results

A body result is reused only when the body fingerprint matches. The fingerprint
combines the source content hash, the module interface hash, the cache tag, and
a context hash of all loaded interfaces. Diagnostics are stored with the entry
and replayed in source order when the body is skipped.

## Manifest

The manifest is written after a complete, error-free check. It stores enough
information to replay the result of a no-op check:

- the root path and cache tag,
- every module path and content hash,
- every module interface-bytes hash,
- every module's imports and their resolved paths,
- all diagnostics, in order.

On startup the compiler hashes every listed source file in parallel. If all
hashes match, it replays the manifest and exits without loading a module. If
any file changed, it falls through to the module graph path.

## Parallelism and memory

Manifest hashing is the only parallel phase. It uses at most `--jobs N` threads
(default: online CPUs, capped at 8, forced to 1 when total RAM is under 3 GB).
The rest of checking is single-threaded in v0.0.2, which keeps memory use
predictable on small machines. Each hashing worker keeps one reusable file
buffer (thread-local), so hashing many small files does not allocate per file.

## Recovery

- Writes go to `<name>.tmp` and are renamed into place.
- A truncated or garbled entry fails the magic/checksum test and is ignored.
- A failed cache write increments `write_errors` but does not fail the check.
- `--clear-cache` deletes regular files in the cache directory.
- `--no-cache` bypasses the cache entirely.
- `ZAG_CACHE_DIR` or `--cache-dir` can point at a different directory.

## Size

The cache holds one entry per source path plus one manifest. It therefore grows
with the number of source files, not with the number of edits. There is no
background process and no unbounded journal. `--clear-cache` is the explicit
reset.
