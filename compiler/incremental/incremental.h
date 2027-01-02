/* incremental.h - cache-aware incremental checking driver. */
#ifndef ZAG_INCREMENTAL_H
#define ZAG_INCREMENTAL_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../cache/cache.h"

typedef struct CheckOptions {
    bool use_cache;        /* --no-cache disables reads and writes */
    bool clear_cache;      /* --clear-cache wipes the cache first */
    bool stats;            /* --stats prints cache statistics */
    bool why;              /* --why explains each module decision */
    bool timings;          /* --timings prints phase timings */
    bool ownership;        /* ownership/borrow checking (default on) */
    const char *cache_dir; /* --cache-dir override */
    int jobs;              /* --jobs N (0 = auto; check is single-threaded) */
    bool low_memory;       /* two-phase parse: headers first, bodies on demand */
    bool fast_memory;      /* force the single-pass parse (higher peak RSS) */
} CheckOptions;

typedef struct CheckOutcome {
    int rc;                 /* 0 ok, 1 diagnostics */
    bool used_incremental;  /* false when the safe fallback ran */
    bool fallback;
    CacheStats stats;
    double total_ms;
    double hash_ms;
    double load_ms;
    double lex_ms;          /* part of load_ms */
    double parse_ms;         /* part of load_ms */
    double module_ms;        /* part of load_ms: module build, resolution */
    double body_ms;
    double write_ms;
    double fallback_ms;
    const char *cache_dir;
} CheckOutcome;

/* Checks `root_file`. Diagnostics are left in `diag` for the caller to emit.
 * On any cache inconsistency the driver transparently falls back to a full
 * parse and semantic analysis (never to stale data). */
int incremental_check(Arena *arena, Diag *diag, const char *root_file,
                      const CheckOptions *opts, CheckOutcome *out);

/* Builds the cache tag (compiler version + cache format + options). */
const char *incremental_cache_tag(Arena *arena, bool ownership);

#endif /* ZAG_INCREMENTAL_H */
