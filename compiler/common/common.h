/* common.h - shared utilities for the Zag compiler.
 *
 * Memory strategy: all compiler-side allocations (tokens, AST, symbol tables,
 * ZIR, message strings) come from arena allocators that are destroyed at the
 * end of a compilation. This keeps the compiler leak-free by construction.
 */
#ifndef ZAG_COMMON_H
#define ZAG_COMMON_H

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <direct.h>
#include <io.h>
#define strdup _strdup
#define strtok_r strtok_s
#define access _access
#ifndef X_OK
#define X_OK 0
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#endif

/* ------------------------------------------------------------------ */
/* Arena allocator                                                      */
/* ------------------------------------------------------------------ */

typedef struct ArenaChunk ArenaChunk;
typedef struct Arena {
    ArenaChunk *chunks;   /* linked list of chunks; the head is the active one */
    size_t total;         /* total bytes allocated from the arena */
    void *intern;         /* lazily created string-interning table */
} Arena;

Arena *arena_create(void);
void arena_destroy(Arena *a);
void arena_reset(Arena *a);   /* frees all but one small chunk for reuse */
/* Rewinds the arena to empty but keeps its largest chunk (up to `keep_max`
 * bytes) for reuse. A per-module scratch arena then pays one malloc for the
 * whole compilation instead of one per module. */
void arena_rewind(Arena *a, size_t keep_max);

/* Mark/release for short-lived scratch work: everything allocated after the
 * mark is reclaimed and the marked chunk rewinds to its previous fill. */
typedef struct ArenaMark {
    ArenaChunk *chunk;
    size_t used;
    size_t total;
} ArenaMark;
ArenaMark arena_mark(Arena *a);
void arena_release(Arena *a, ArenaMark m);
void *arena_alloc(Arena *a, size_t n);                 /* 16-byte aligned */
void *arena_calloc(Arena *a, size_t n);                /* zeroed memory   */
void *arena_resize(Arena *a, void *old, size_t oldn, size_t newn);
char *arena_memdup(Arena *a, const void *p, size_t n);
char *arena_strdup(Arena *a, const char *s);
char *arena_strndup(Arena *a, const char *s, size_t n);
char *arena_sprintf(Arena *a, const char *fmt, ...);
/* Concatenation without a format string. Declaration names are built per
 * symbol, where vsnprintf costs more than the allocation it feeds. */
char *arena_concat2(Arena *a, const char *s1, const char *s2);
char *arena_concat3(Arena *a, const char *s1, const char *s2, const char *s3);
char *arena_concat4(Arena *a, const char *s1, const char *s2, const char *s3,
                    const char *s4);

/* Interns a string for the lifetime of the arena. Repeated identifiers
 * return the same pointer, which cuts AST memory for large projects. */
char *arena_intern(Arena *a, const char *s, size_t n);

/* ------------------------------------------------------------------ */
/* Performance counters (opt-in reporting)                              */
/* ------------------------------------------------------------------ */

/* Stage timers and allocation counters. They are cheap (one clock read per
 * stage, one increment per arena allocation) and are only *printed* when the
 * user asks for --stats/--timings/--profile, so normal output stays clean. */
typedef enum {
    ZP_LEX = 0,
    ZP_PARSE,
    ZP_RESOLVE,
    ZP_SEM,
    ZP_ZIR,
    ZP_LLVM_IR,
    ZP_LLVM_OPT,
    ZP_LLVM_EMIT,
    ZP_LINK,
    ZP_HASH,
    ZP_CACHE_READ,
    ZP_CACHE_WRITE,
    ZP_RUNTIME_BUILD,
    ZP_COUNT
} ZagStage;

typedef struct ZagPerf {
    double stage_ms[ZP_COUNT];
    uint64_t allocs;        /* arena_alloc calls */
    uint64_t alloc_bytes;   /* bytes handed out by arenas */
    uint64_t chunks;        /* arena chunks allocated (malloc calls) */
    uint64_t arenas;        /* arena_create calls */
    uint64_t checks;        /* modules whose body was checked */
    uint64_t cached_modules;/* modules restored from the cache */
    double start_ms;
} ZagPerf;

extern ZagPerf zag_perf;

void zag_perf_reset(void);
double zag_perf_now_ms(void);
/* Adds `ms` to a stage. */
void zag_perf_add(ZagStage s, double ms);
/* Returns free heap pages to the OS where the allocator supports it
 * (glibc malloc_trim). Used after releasing large scratch arenas. */
void heap_trim(void);
/* Peak resident set size of this process in kilobytes (0 if unknown). */
long zag_rss_peak_kb(void);
/* Current resident set size in kilobytes (0 if unknown). */
long zag_rss_kb(void);
const char *zag_stage_name(ZagStage s);

/* ------------------------------------------------------------------ */
/* Hashing                                                              */
/* ------------------------------------------------------------------ */

/* Fast, deterministic 64-bit hash (xxhash-style; not cryptographic). */
uint64_t zag_hash64(const void *data, size_t len);
/* Faster for short, length-known keys (identifiers, symbol and path names). */
uint64_t zag_hash_name(const char *s, size_t n);
uint64_t zag_hash_mix(uint64_t h, uint64_t v);

/* ------------------------------------------------------------------ */
/* String-keyed hash map (open addressing, arena-backed, no deletion)   */
/* ------------------------------------------------------------------ */

typedef struct StrMapSlot {
    const char *key;
    size_t klen;
    uint64_t hash;
    void *val;
} StrMapSlot;

typedef struct StrMap {
    StrMapSlot *slots;
    size_t cap;      /* power of two */
    size_t count;
    Arena *arena;
} StrMap;

void strmap_init(StrMap *m, Arena *arena);
void *strmap_get(StrMap *m, const char *key, size_t klen);
void *strmap_get_cstr(StrMap *m, const char *key);
/* Returns false when the key already exists (the old value is kept). */
bool strmap_put(StrMap *m, const char *key, size_t klen, void *val);
/* Inserts `val` or returns the value already stored. `inserted` reports
 * which happened; hashing the key once instead of once per call. */
void *strmap_put_or_get(StrMap *m, const char *key, size_t klen, void *val,
                        bool *inserted);

/* Growable typed array with an explicit capacity. `items` is arena-backed;
 * growth is amortized doubling, so n pushes allocate O(n) memory, not O(n^2).
 * Usage: Vec v; vec_init(&v, arena); T *p = vec_push(&v, sizeof(T)); */
typedef struct Vec {
    void *items;
    size_t count;
    size_t cap;
    size_t item_size;
    Arena *arena;
} Vec;

void vec_init(Vec *v, Arena *arena, size_t item_size);
void *vec_push(Vec *v);
void vec_reserve(Vec *v, size_t want);

/* ------------------------------------------------------------------ */
/* Source locations                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *file;   /* borrowed: file name (arena or static) */
    int line;           /* 1-based */
    int col;            /* 1-based */
} Loc;

static inline Loc loc_make(const char *file, int line, int col) {
    Loc l; l.file = file; l.line = line; l.col = col; return l;
}

/* ------------------------------------------------------------------ */
/* Growable string buffer                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    char *data;
    size_t len, cap;
    Arena *arena;
} StrBuf;

void sb_init(StrBuf *sb, Arena *arena);
/* Ensures room for `extra` more bytes plus the terminator. */
void sb_reserve(StrBuf *sb, size_t extra);
void sb_putc(StrBuf *sb, char c);
void sb_putn(StrBuf *sb, const char *s, size_t n);
void sb_puts(StrBuf *sb, const char *s);
void sb_printf(StrBuf *sb, const char *fmt, ...);
void sb_clear(StrBuf *sb);
const char *sb_cstr(StrBuf *sb);   /* NUL-terminated view of the buffer */

/* ------------------------------------------------------------------ */
/* Generic growable list of pointers                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    void **items;
    size_t count;
    Arena *arena;
} PtrList;

void ptrlist_init(PtrList *l, Arena *arena);
void ptrlist_push(PtrList *l, void *item);
void *ptrlist_pop(PtrList *l);

/* Typed helper macros. V is a PtrList*. */
#define list_count(V) ((V)->count)
#define list_at(T, V, I) ((T *)(V)->items[(I)])
#define list_first(T, V) ((T *)((V)->count ? (V)->items[0] : NULL))
#define list_last(T, V) ((T *)((V)->count ? (V)->items[(V)->count - 1] : NULL))

/* Iterate: `T **it; list_for(T, list, it) { (*it)->... }` */
#define list_for(T, V, IT) \
    for (T **IT = (T **)((V)->items), **_end_##IT = (T **)((V)->items + (V)->count); \
         IT < _end_##IT; ++IT)

/* ------------------------------------------------------------------ */
/* File IO                                                              */
/* ------------------------------------------------------------------ */

/* Reads an entire file. Returns 0 on success. The buffer is allocated from
 * `arena` and always NUL-terminated (the NUL is not part of `len`). */
/* Cheap identity of a file used by the incremental cache's warm path:
 * size, modification/change time in nanoseconds and inode number. When all
 * fields match the recorded values the file is assumed unchanged and need not
 * be read; ZAG_STRICT_HASH=1 disables that shortcut. */
typedef struct FileSig {
    uint64_t size;
    uint64_t mtime_ns;
    uint64_t ctime_ns;
    uint64_t inode;
} FileSig;

int read_entire_file(Arena *arena, const char *path, char **out_data, size_t *out_len);
/* Reads a file in one pass and hashes the bytes as they arrive. `out_hash`
 * may be NULL to skip hashing (the caller already has a verified hash).
 * `sig` (when
 * non-NULL) receives the file identity from the same fstat. */
int read_entire_file_hashed(Arena *arena, const char *path, char **out_data,
                            size_t *out_len, uint64_t *out_hash, FileSig *sig);
bool file_signature(const char *path, FileSig *out);
static inline bool file_sig_eq(const FileSig *a, const FileSig *b) {
    return a->size == b->size && a->mtime_ns == b->mtime_ns &&
           a->ctime_ns == b->ctime_ns && a->inode == b->inode;
}
/* Reads and hashes a file without retaining its contents (thread-safe). */
int hash_file_fast(const char *path, uint64_t *out_hash, size_t *out_size);
/* Releases the calling thread's reusable hashing buffer. Call it from a
 * hashing worker before it exits so the buffer does not outlive the work. */
void hash_file_fast_release(void);
int write_entire_file(const char *path, const char *data, size_t len);
int file_exists(const char *path);
/* Size of a regular file in bytes, 0 when it cannot be read. Portable:
 * fopen/fseek/ftell only, no POSIX stat. */
uint64_t file_size_bytes(const char *path);
int dir_exists(const char *path);
int mkdir_p(const char *path);
/* Recursively deletes a file or directory. Best effort; ignores ENOENT. */
int remove_tree(const char *path);

/* Runs a program without a shell. `argv` is NULL-terminated. When
 * `stdout_path` is set the child's stdout is redirected to that file.
 * Returns the child's exit status, or -1 if it could not be started. */
int run_program(char *const argv[], const char *stdout_path);

/* ------------------------------------------------------------------ */
/* Misc string helpers                                                  */
/* ------------------------------------------------------------------ */

bool str_ieq(const char *a, const char *b);          /* identifier equality */
char *path_join(Arena *a, const char *dir, const char *name);

char *path_dirname(Arena *a, const char *path);
const char *path_basename(const char *path);
const char *path_extension(const char *path);        /* "" or ".zag" */
bool str_has_suffix(const char *s, const char *suffix);
int str_replace_all(StrBuf *out, const char *s, const char *from, const char *to);

#endif /* ZAG_COMMON_H */
