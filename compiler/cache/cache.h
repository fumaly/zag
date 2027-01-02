/* cache.h - persistent, content-addressed incremental compilation cache.
 *
 * The cache stores one entry per source module:
 *   - the module's *interface* (function signatures and struct layouts),
 *   - the interface hash (a Merkle hash over the interface and the interface
 *     hashes of its imports),
 *   - cached body-check diagnostics and a body fingerprint.
 *
 * Correctness rules:
 *   - every lookup is keyed by the full content hash of the source file, never
 *     by timestamps;
 *   - a cached interface is only accepted when the interface hashes of all of
 *     its imports still match the ones recorded when it was produced;
 *   - every entry carries a checksum and a compiler/format tag; a mismatch is
 *     treated as a miss (safe recomputation), never as valid data.
 */
#ifndef ZAG_CACHE_H
#define ZAG_CACHE_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../ast/ast.h"
#include "../modules/modules.h"
#include "../semantic/semantic.h"

#define ZAG_CACHE_FORMAT 6

/* Entries are packed into a small, fixed number of shard files instead of one
 * file per module. Creating a file per module costs ~35 us on Linux
 * (open+write+close plus directory/inode work), which dominated a cold check
 * on large projects; rewriting 64 shards costs about the same as writing the
 * bytes once. Shards are chosen by path hash, so a shard holds the entries of
 * unrelated modules and a single-module edit touches one shard. */
#define ZAG_CACHE_SHARDS 64
/* A shard is compacted (rewritten with one entry per path) once it exceeds
 * this size, which bounds the cache to ZAG_CACHE_SHARDS * this value. */
#define ZAG_CACHE_SHARD_MAX (8u * 1024u * 1024u)

typedef struct CacheStats {
    uint64_t lookups;
    uint64_t hits;
    uint64_t misses;
    uint64_t corrupt;
    uint64_t writes;
    uint64_t write_errors;
    uint64_t bytes_hashed;
    uint64_t modules;
    uint64_t parsed;
    uint64_t interface_hits;
    uint64_t body_hits;
    uint64_t body_misses;
    uint64_t manifest_hits;
    uint64_t local_hits;
    uint64_t invalidated_self;  /* module re-checked because its own source changed */
    uint64_t invalidated_deps;  /* module re-checked because a dependency changed */
} CacheStats;

typedef struct CacheEntry {
    bool valid;
    const char *path;
    const char *tag;
    uint64_t content_hash;
    uint64_t iface_hash;        /* Merkle: interface bytes + import hashes */
    uint64_t iface_bytes_hash;  /* interface bytes alone */
    uint64_t context_hash;   /* hash of every loaded interface at write time */
    bool body_valid;
    bool body_ok;
    bool body_capped;
    uint64_t body_fingerprint;
    char **imports;
    size_t nimports;
    uint64_t *import_hashes;
    DiagEntry *diags;
    size_t ndiags;
    const unsigned char *raw;   /* whole entry file (arena copy) */
    size_t raw_len;
    size_t iface_off, iface_len;
    size_t meta_off, meta_len;
} CacheEntry;

typedef struct ShardSlot {
    size_t off;             /* offset of the entry bytes inside the shard */
    size_t len;
    uint64_t content_hash;
} ShardSlot;

/* One shard: the on-disk index built from the last read, plus the entries
 * this run appended (flushed in one rewrite at the end of the run). */
typedef struct Shard {
    bool indexed;           /* on-disk index built */
    bool loaded;            /* the shard file existed when indexed */
    size_t on_disk_bytes;
    StrMap by_path;         /* path -> ShardSlot* (last entry wins) */
    StrBuf pending;         /* entries written this run, length-prefixed */
    StrMap pending_path;    /* path -> ShardSlot* inside `pending` */
    size_t live_bytes;      /* bytes of the entries indexed from disk */
    bool dirty;
} Shard;

typedef struct CacheDB {
    Arena *arena;
    Arena *shard_arena;         /* survives the per-entry mark/release */
    char *dir;
    const char *tag;
    uint64_t tag_hash;
    bool enabled;
    bool dir_ready;             /* cache directory verified this run */
    bool scrub_done;            /* legacy entry files removed */
    CacheStats stats;
    StrMap entries;             /* path -> CacheEntry* */
    Shard shards[ZAG_CACHE_SHARDS];
} CacheDB;

/* Opens (or creates lazily) the cache. `root_file` determines the default
 * directory (<dir of root>/.zag-cache); `dir_override` (or ZAG_CACHE_DIR)
 * overrides it. `tag` must change whenever cached data becomes incompatible. */
CacheDB *cache_open(Arena *arena, const char *root_file, bool enabled,
                    const char *dir_override, const char *tag);

/* Looks up a module by path and current content hash. Returns NULL on a miss,
 * a stale entry, or a corrupted file. */
CacheEntry *cache_lookup(CacheDB *db, const char *path, uint64_t content_hash);

/* Rebuilds Module declarations (structs and function signatures) from an
 * entry. Types are decoded against structs already registered in `s`.
 * Returns false if the entry is internally inconsistent. */
bool cache_materialize(CacheDB *db, CacheEntry *e, Module *m, Sem *s);

/* Canonical interface hash of a module (Merkle: interface bytes + sorted
 * import interface hashes). */
uint64_t cache_interface_hash(Arena *arena, Module *m);
void cache_interface_hashes(Arena *arena, Module *m, uint64_t *bytes_hash,
                            uint64_t *merkle_hash);
/* Encodes the canonical interface into `out` (arena-backed) and returns the
 * hash of those bytes. Callers that write an entry can keep the bytes instead
 * of encoding the same interface twice. */
uint64_t cache_encode_interface(Arena *arena, Module *m, StrBuf *out);
/* Merkle half of the interface hash when the canonical interface bytes are
 * already hashed (an entry stores that value, so loading need not re-encode). */
uint64_t cache_merkle_hash(Arena *arena, Module *m, uint64_t bytes_hash);

uint64_t cache_body_fingerprint(uint64_t content_hash, uint64_t iface_hash,
                                uint64_t tag_hash, uint64_t context_hash);

/* Writes (atomically) an entry for `m`. Body diagnostics are recorded when
 * body_valid is true. Returns true on success. */
/* `iface`/`iface_len`/`iface_bytes_hash` may be supplied when the caller has
 * already encoded the interface; pass NULL/0 to encode it here. */
bool cache_write(CacheDB *db, Module *m, bool body_valid, bool body_ok,
                 bool body_capped, DiagEntry *diags, size_t ndiags,
                 uint64_t context_hash, const char *iface, size_t iface_len,
                 uint64_t iface_bytes_hash);

/* ---- whole-program manifest -------------------------------------- */
/* The manifest records every source file of the last complete check and its
 * content hash. When all hashes still match, the recorded result can be
 * replayed without loading any module. */
typedef struct ManifestMod {
    const char *name;       /* module name; "" for the root file */
    const char *path;
    uint64_t content_hash;
    uint64_t iface_bytes_hash;
    FileSig sig;            /* warm-path identity of the source file */
    uint32_t diag_start;
    uint32_t diag_count;
    char **imports;
    char **dep_paths;
    size_t nimports;
} ManifestMod;

typedef struct Manifest {
    bool valid;
    bool complete;
    const char *root;
    uint64_t context_hash;
    ManifestMod *mods;
    size_t nmods;
    DiagEntry *diags;
    size_t ndiags;
} Manifest;

bool cache_manifest_load(CacheDB *db, const char *root, Manifest *out);
bool cache_manifest_write(CacheDB *db, const char *root, bool complete,
                          uint64_t context_hash, const ManifestMod *mods,
                          size_t nmods, DiagEntry *diags, size_t ndiags);

/* Deletes every file in the cache directory. */
void cache_clear(CacheDB *db);

/* Flushes buffered shard entries to disk. Must be called once at the end of a
 * run; without it the entries written during the run are dropped (safe, just
 * slower next time). */
void cache_finish(CacheDB *db);

void cache_report(CacheDB *db, FILE *out);

/* Fast whole-file content hash (also updates stats). */
uint64_t cache_hash_file(CacheDB *db, const char *path, size_t *out_size, bool *ok);

#endif /* ZAG_CACHE_H */
