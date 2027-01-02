/* common.c - arena allocator, string buffers, lists, file IO. */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1   /* st_mtimespec/st_ctimespec under _POSIX_C_SOURCE */
#endif
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0600  /* GetFileInformationByHandleEx / FileBasicInfo */
#endif
#define _POSIX_C_SOURCE 200809L
#include "common.h"

#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#include <psapi.h>
#define mkdir(path, mode) _mkdir(path)
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

/* ------------------------------------------------------------------ */
/* Performance counters                                                 */
/* ------------------------------------------------------------------ */

ZagPerf zag_perf;

void zag_perf_reset(void) {
    memset(&zag_perf, 0, sizeof zag_perf);
    zag_perf.start_ms = 0;
}

double zag_perf_now_ms(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq;
    static int have_freq = 0;
    LARGE_INTEGER now;
    if (!have_freq) {
        QueryPerformanceFrequency(&freq);
        have_freq = 1;
    }
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

void zag_perf_add(ZagStage s, double ms) {
    if ((int)s >= 0 && s < ZP_COUNT) zag_perf.stage_ms[s] += ms;
}

void heap_trim(void) {
#if defined(__GLIBC__)
    extern int malloc_trim(size_t) __attribute__((weak));
    if (malloc_trim) malloc_trim(0);
#endif
}

long zag_rss_kb(void) {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
        return (long)(pmc.WorkingSetSize / 1024);
    return 0;
#elif defined(__linux__)
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    unsigned long total = 0, resident = 0;
    int n = fscanf(f, "%lu %lu", &total, &resident);
    fclose(f);
    if (n != 2) return 0;
    long page = (long)(sysconf(_SC_PAGESIZE) / 1024);
    return (long)resident * (page ? page : 4);
#elif defined(__APPLE__)
    /* _POSIX_C_SOURCE hides ru_maxrss, so ask the kernel directly. */
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  (task_info_t)&info, &count) != KERN_SUCCESS)
        return 0;
    return (long)(info.resident_size / 1024);
#else
    return 0;
#endif
}

long zag_rss_peak_kb(void) {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
        return (long)(pmc.PeakWorkingSetSize / 1024);
    return 0;
#elif defined(__APPLE__)
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  (task_info_t)&info, &count) != KERN_SUCCESS)
        return 0;
    return (long)(info.resident_size_max / 1024);
#else
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) return (long)ru.ru_maxrss;  /* already KiB */
    return 0;
#endif
}

const char *zag_stage_name(ZagStage s) {
    switch (s) {
    case ZP_LEX: return "lex";
    case ZP_PARSE: return "parse";
    case ZP_RESOLVE: return "resolve";
    case ZP_SEM: return "check bodies";
    case ZP_ZIR: return "zir";
    case ZP_LLVM_IR: return "llvm ir";
    case ZP_LLVM_OPT: return "llvm opt";
    case ZP_LLVM_EMIT: return "object emit";
    case ZP_LINK: return "link";
    case ZP_HASH: return "hash";
    case ZP_CACHE_READ: return "cache read";
    case ZP_CACHE_WRITE: return "cache write";
    case ZP_RUNTIME_BUILD: return "runtime build";
    default: return "?";
    }
}

/* ------------------------------------------------------------------ */
/* Arena                                                                */
/* ------------------------------------------------------------------ */

#define ARENA_CHUNK_MIN (64 * 1024)

struct ArenaChunk {
    ArenaChunk *next;
    size_t used;    /* bytes used in this chunk (data starts after the header) */
    size_t cap;     /* capacity of this chunk */
    /* chunk data follows the header, aligned to 16 bytes */
};

static char *chunk_data(ArenaChunk *c) { return (char *)c + sizeof(ArenaChunk); }

static ArenaChunk *chunk_new(size_t want) {
    size_t cap = sizeof(ArenaChunk) + want;
    ArenaChunk *c = (ArenaChunk *)malloc(cap);
    if (!c) {
        fprintf(stderr, "zag: out of memory allocating arena chunk of %zu bytes\n", cap);
        exit(70);
    }
    c->next = NULL;
    c->used = 0;
    c->cap = want;
    zag_perf.chunks++;
    return c;
}

Arena *arena_create(void) {
    zag_perf.arenas++;
    Arena *a = (Arena *)calloc(1, sizeof(Arena));
    if (!a) {
        fprintf(stderr, "zag: out of memory\n");
        exit(70);
    }
    return a;
}

void arena_destroy(Arena *a) {
    if (!a) return;
    ArenaChunk *c = a->chunks;
    while (c) {
        ArenaChunk *n = c->next;
        free(c);
        c = n;
    }
    free(a);
}

void arena_reset(Arena *a) {
    if (!a) return;
    ArenaChunk *keep = NULL;
    ArenaChunk *c = a->chunks;
    if (c && c->cap == ARENA_CHUNK_MIN) {
        keep = c;
        c = c->next;
        keep->next = NULL;
        keep->used = 0;
    }
    while (c) {
        ArenaChunk *n = c->next;
        free(c);
        c = n;
    }
    a->chunks = keep;
    a->total = 0;
}

void arena_rewind(Arena *a, size_t keep_max) {
    if (!a) return;
    ArenaChunk *keep = NULL;
    ArenaChunk *c = a->chunks;
    while (c) {
        ArenaChunk *n = c->next;
        if (!keep && c->cap <= keep_max) { keep = c; keep->next = NULL; }
        else free(c);
        c = n;
    }
    if (keep) keep->used = 0;
    a->chunks = keep;
    a->total = 0;
}

ArenaMark arena_mark(Arena *a) {
    ArenaMark m;
    m.chunk = a->chunks;
    m.used = a->chunks ? a->chunks->used : 0;
    m.total = a->total;
    return m;
}

void arena_release(Arena *a, ArenaMark m) {
    while (a->chunks && a->chunks != m.chunk) {
        ArenaChunk *n = a->chunks->next;
        free(a->chunks);
        a->chunks = n;
    }
    if (a->chunks) a->chunks->used = m.used;
    a->total = m.total;
}

void *arena_alloc(Arena *a, size_t n) {
    n = (n + 15) & ~(size_t)15;   /* keep 16-byte alignment */
    ArenaChunk *c = a->chunks;
    if (!c || c->used + n > c->cap) {
        size_t want = n > ARENA_CHUNK_MIN ? n : ARENA_CHUNK_MIN;
        ArenaChunk *nc = chunk_new(want);
        nc->next = a->chunks;
        a->chunks = nc;
        c = nc;
    }
    void *p = chunk_data(c) + c->used;
    c->used += n;
    a->total += n;
    zag_perf.allocs++;
    zag_perf.alloc_bytes += n;
    return p;
}

void *arena_calloc(Arena *a, size_t n) {
    void *p = arena_alloc(a, n);
    memset(p, 0, n);
    return p;
}

void *arena_resize(Arena *a, void *old, size_t oldn, size_t newn) {
    if (newn <= oldn) return old;
    void *p = arena_alloc(a, newn);
    if (oldn && old) memcpy(p, old, oldn);
    return p;
}

char *arena_memdup(Arena *a, const void *p, size_t n) {
    char *d = (char *)arena_alloc(a, n);
    memcpy(d, p, n);
    return d;
}

char *arena_strdup(Arena *a, const char *s) {
    return arena_strndup(a, s, strlen(s));
}

char *arena_strndup(Arena *a, const char *s, size_t n) {
    char *d = (char *)arena_alloc(a, n + 1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

char *arena_sprintf(Arena *a, const char *fmt, ...) {
    /* Most formatted strings are short symbol or path names: format into a
     * stack buffer so the common case needs one vsnprintf, not two. */
    char stackbuf[256];
    va_list ap;
    va_start(ap, fmt);
    int need = vsnprintf(stackbuf, sizeof stackbuf, fmt, ap);
    va_end(ap);
    if (need < 0) return arena_strdup(a, "");
    if ((size_t)need < sizeof stackbuf)
        return arena_memdup(a, stackbuf, (size_t)need + 1);
    char *buf = (char *)arena_alloc(a, (size_t)need + 1);
    va_start(ap, fmt);
    vsnprintf(buf, (size_t)need + 1, fmt, ap);
    va_end(ap);
    return buf;
}

static char *arena_concat(Arena *a, const char *const *parts, size_t n) {
    size_t total = 1;
    for (size_t i = 0; i < n; i++) total += parts[i] ? strlen(parts[i]) : 0;
    char *buf = (char *)arena_alloc(a, total);
    char *p = buf;
    for (size_t i = 0; i < n; i++) {
        if (!parts[i]) continue;
        size_t len = strlen(parts[i]);
        memcpy(p, parts[i], len);
        p += len;
    }
    *p = '\0';
    return buf;
}

char *arena_concat2(Arena *a, const char *s1, const char *s2) {
    const char *parts[] = {s1, s2};
    return arena_concat(a, parts, 2);
}

char *arena_concat3(Arena *a, const char *s1, const char *s2, const char *s3) {
    const char *parts[] = {s1, s2, s3};
    return arena_concat(a, parts, 3);
}

char *arena_concat4(Arena *a, const char *s1, const char *s2, const char *s3,
                    const char *s4) {
    const char *parts[] = {s1, s2, s3, s4};
    return arena_concat(a, parts, 4);
}

/* ------------------------------------------------------------------ */
/* Hashing                                                              */
/* ------------------------------------------------------------------ */

static inline uint64_t rotl64(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t read64(const unsigned char *p) {
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

uint64_t zag_hash_mix(uint64_t h, uint64_t v) {
    h ^= v * 0x9E3779B97F4A7C15ull;
    h = rotl64(h, 27) * 5 + 0x52DCE729ull;
    return h;
}

/* Short keys (identifiers, type names, paths) dominate map traffic. This
 * variant mixes one machine word at a time and finishes with the same
 * avalanche as zag_hash64; it is used where the length is already known. */
uint64_t zag_hash_name(const char *s, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ ((uint64_t)n * 0xC2B2AE3D27D4EB4Full);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t k;
        memcpy(&k, s + i, 8);
        h = rotl64(h ^ k, 29) * 0x9E3779B185EBCA87ull;
    }
    if (i < n) {
        uint64_t k = 0;
        memcpy(&k, s + i, n - i);
        h = (h ^ k) * 0x9E3779B185EBCA87ull;
    }
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h;
}

typedef struct {
    uint64_t a, b, c, d;
    uint64_t total;
    unsigned char buf[32];
    size_t nbuf;
} HashStream;

static void hs_block(HashStream *s, const unsigned char *p) {
    s->a = rotl64(s->a ^ read64(p), 31) * 0x9E3779B185EBCA87ull;
    s->b = rotl64(s->b ^ read64(p + 8), 29) * 0xC2B2AE3D27D4EB4Full;
    s->c = rotl64(s->c ^ read64(p + 16), 27) * 0x165667B19E3779F9ull;
    s->d = rotl64(s->d ^ read64(p + 24), 25) * 0x27D4EB2F165667C5ull;
}

static void hs_init(HashStream *s) {
    s->a = 0x9E3779B97F4A7C15ull;
    s->b = 0xC2B2AE3D27D4EB4Full;
    s->c = 0x165667B19E3779F9ull;
    s->d = 0x27D4EB2F165667C5ull;
    s->total = 0;
    s->nbuf = 0;
}

static void hs_update(HashStream *s, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    s->total += len;
    if (s->nbuf) {
        size_t take = 32 - s->nbuf;
        if (take > len) take = len;
        memcpy(s->buf + s->nbuf, p, take);
        s->nbuf += take;
        p += take;
        len -= take;
        if (s->nbuf < 32) return;
        hs_block(s, s->buf);
        s->nbuf = 0;
    }
    while (len >= 32) {
        hs_block(s, p);
        p += 32;
        len -= 32;
    }
    if (len) {
        memcpy(s->buf, p, len);
        s->nbuf = len;
    }
}

static uint64_t hs_final(HashStream *s) {
    uint64_t h = s->a ^ rotl64(s->b, 17) ^ rotl64(s->c, 33) ^ rotl64(s->d, 49);
    const unsigned char *p = s->buf;
    size_t len = s->nbuf;
    while (len >= 8) {
        h = rotl64(h ^ read64(p), 31) * 0x9E3779B185EBCA87ull;
        p += 8;
        len -= 8;
    }
    if (len) {
        uint64_t k = 0;
        memcpy(&k, p, len);
        h ^= k;
        h *= 0x9E3779B185EBCA87ull;
    }
    h ^= s->total * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h;
}

uint64_t zag_hash64(const void *data, size_t len) {
    /* Four independent 64-bit lanes keep the dependency chain short; this is
     * a non-cryptographic content hash used for cache keys. */
    const unsigned char *p = (const unsigned char *)data;
    size_t total = len;
    uint64_t a = 0x9E3779B97F4A7C15ull;
    uint64_t b = 0xC2B2AE3D27D4EB4Full;
    uint64_t c = 0x165667B19E3779F9ull;
    uint64_t d = 0x27D4EB2F165667C5ull;
    while (len >= 32) {
        a = rotl64(a ^ read64(p), 31) * 0x9E3779B185EBCA87ull;
        b = rotl64(b ^ read64(p + 8), 29) * 0xC2B2AE3D27D4EB4Full;
        c = rotl64(c ^ read64(p + 16), 27) * 0x165667B19E3779F9ull;
        d = rotl64(d ^ read64(p + 24), 25) * 0x27D4EB2F165667C5ull;
        p += 32;
        len -= 32;
    }
    uint64_t h = a ^ rotl64(b, 17) ^ rotl64(c, 33) ^ rotl64(d, 49);
    while (len >= 8) {
        h = rotl64(h ^ read64(p), 31) * 0x9E3779B185EBCA87ull;
        p += 8;
        len -= 8;
    }
    if (len) {
        uint64_t k = 0;
        memcpy(&k, p, len);
        h ^= k;
        h *= 0x9E3779B185EBCA87ull;
    }
    h ^= (uint64_t)total * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h;
}

/* ------------------------------------------------------------------ */
/* String interning                                                     */
/* ------------------------------------------------------------------ */

static void strmap_rehash(StrMap *m, size_t ncap);

char *arena_intern(Arena *a, const char *s, size_t n) {
    StrMap *m = (StrMap *)a->intern;
    if (!m) {
        m = (StrMap *)arena_calloc(a, sizeof(StrMap));
        strmap_init(m, a);
        a->intern = m;
    }
    if (m->cap == 0 || (m->count + 1) * 4 >= m->cap * 3)
        strmap_rehash(m, m->cap ? m->cap * 2 : 256);
    /* one hash per identifier occurrence: probe, then insert the copy */
    uint64_t h = zag_hash_name(s, n);
    size_t i = h & (m->cap - 1);
    for (;;) {
        StrMapSlot *slot = &m->slots[i];
        if (!slot->key) {
            char *copy = arena_strndup(a, s, n);
            slot->key = copy;
            slot->klen = n;
            slot->hash = h;
            slot->val = copy;
            m->count++;
            return copy;
        }
        if (slot->hash == h && slot->klen == n && memcmp(slot->key, s, n) == 0)
            return (char *)slot->val;
        i = (i + 1) & (m->cap - 1);
    }
}

/* ------------------------------------------------------------------ */
/* StrMap                                                               */
/* ------------------------------------------------------------------ */

static void strmap_rehash(StrMap *m, size_t ncap) {
    StrMapSlot *old = m->slots;
    size_t oldcap = m->cap;
    m->slots = (StrMapSlot *)arena_calloc(m->arena, ncap * sizeof(StrMapSlot));
    m->cap = ncap;
    m->count = 0;
    for (size_t i = 0; i < oldcap; i++) {
        if (!old[i].key) continue;
        size_t j = old[i].hash & (ncap - 1);
        while (m->slots[j].key) j = (j + 1) & (ncap - 1);
        m->slots[j] = old[i];
        m->count++;
    }
}

void strmap_init(StrMap *m, Arena *arena) {
    memset(m, 0, sizeof *m);
    m->arena = arena;
}

void *strmap_get(StrMap *m, const char *key, size_t klen) {
    if (!m->cap) return NULL;
    uint64_t h = zag_hash_name(key, klen);
    size_t i = h & (m->cap - 1);
    for (;;) {
        StrMapSlot *s = &m->slots[i];
        if (!s->key) return NULL;
        if (s->hash == h && s->klen == klen && memcmp(s->key, key, klen) == 0)
            return s->val;
        i = (i + 1) & (m->cap - 1);
    }
}

void *strmap_get_cstr(StrMap *m, const char *key) {
    return strmap_get(m, key, strlen(key));
}

void *strmap_put_or_get(StrMap *m, const char *key, size_t klen, void *val,
                        bool *inserted) {
    if (m->cap == 0 || (m->count + 1) * 4 >= m->cap * 3)
        strmap_rehash(m, m->cap ? m->cap * 2 : 16);
    uint64_t h = zag_hash_name(key, klen);
    size_t i = h & (m->cap - 1);
    for (;;) {
        StrMapSlot *s = &m->slots[i];
        if (!s->key) {
            s->key = key;
            s->klen = klen;
            s->hash = h;
            s->val = val;
            m->count++;
            if (inserted) *inserted = true;
            return val;
        }
        if (s->hash == h && s->klen == klen && memcmp(s->key, key, klen) == 0) {
            if (inserted) *inserted = false;
            return s->val;
        }
        i = (i + 1) & (m->cap - 1);
    }
}

bool strmap_put(StrMap *m, const char *key, size_t klen, void *val) {
    if (m->cap == 0 || (m->count + 1) * 4 >= m->cap * 3)
        strmap_rehash(m, m->cap ? m->cap * 2 : 16);
    uint64_t h = zag_hash_name(key, klen);
    size_t i = h & (m->cap - 1);
    for (;;) {
        StrMapSlot *s = &m->slots[i];
        if (!s->key) {
            s->key = key;
            s->klen = klen;
            s->hash = h;
            s->val = val;
            m->count++;
            return true;
        }
        if (s->hash == h && s->klen == klen && memcmp(s->key, key, klen) == 0)
            return false;
        i = (i + 1) & (m->cap - 1);
    }
}

/* ------------------------------------------------------------------ */
/* Vec                                                                  */
/* ------------------------------------------------------------------ */

void vec_init(Vec *v, Arena *arena, size_t item_size) {
    v->items = NULL;
    v->count = 0;
    v->cap = 0;
    v->item_size = item_size;
    v->arena = arena;
}

void vec_reserve(Vec *v, size_t want) {
    if (want <= v->cap) return;
    size_t ncap = v->cap ? v->cap : 8;
    while (ncap < want) ncap *= 2;
    void *ni = arena_alloc(v->arena, ncap * v->item_size);
    if (v->count) memcpy(ni, v->items, v->count * v->item_size);
    v->items = ni;
    v->cap = ncap;
}

void *vec_push(Vec *v) {
    vec_reserve(v, v->count + 1);
    return (char *)v->items + (v->count++) * v->item_size;
}

/* ------------------------------------------------------------------ */
/* StrBuf                                                               */
/* ------------------------------------------------------------------ */

static void sb_grow(StrBuf *sb, size_t need) {
    if (sb->len + need + 1 <= sb->cap) return;
    size_t ncap = sb->cap ? sb->cap * 2 : 64;
    while (ncap < sb->len + need + 1) ncap *= 2;
    char *nd = (char *)arena_alloc(sb->arena, ncap);
    memcpy(nd, sb->data ? sb->data : "", sb->len);
    nd[sb->len] = '\0';
    sb->data = nd;
    sb->cap = ncap;
}

void sb_reserve(StrBuf *sb, size_t extra) { sb_grow(sb, extra); }

void sb_init(StrBuf *sb, Arena *arena) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    sb->arena = arena;
}

void sb_putc(StrBuf *sb, char c) {
    sb_grow(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void sb_putn(StrBuf *sb, const char *s, size_t n) {
    if (n == 0) { sb_grow(sb, 1); sb->data[sb->len] = '\0'; return; }
    sb_grow(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_puts(StrBuf *sb, const char *s) { sb_putn(sb, s, strlen(s)); }

void sb_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) { va_end(ap2); return; }
    sb_grow(sb, (size_t)need);
    vsnprintf(sb->data + sb->len, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)need;
}

void sb_clear(StrBuf *sb) { sb->len = 0; if (sb->data) sb->data[0] = '\0'; }

const char *sb_cstr(StrBuf *sb) {
    if (!sb->data) return "";
    return sb->data;
}

/* ------------------------------------------------------------------ */
/* PtrList                                                              */
/* ------------------------------------------------------------------ */

void ptrlist_init(PtrList *l, Arena *arena) {
    l->items = NULL;
    l->count = 0;
    l->arena = arena;
}

void ptrlist_push(PtrList *l, void *item) {
    /* stores capacity in a header just before the items */
    size_t cap;
    if (!l->items) {
        cap = 8;
        size_t *hdr = (size_t *)arena_alloc(l->arena, sizeof(size_t) + cap * sizeof(void *));
        hdr[0] = cap;
        l->items = (void **)(hdr + 1);
    } else {
        size_t *hdr = ((size_t *)l->items) - 1;
        cap = hdr[0];
        if (l->count == cap) {
            size_t ncap = cap * 2;
            size_t *nhdr = (size_t *)arena_alloc(l->arena, sizeof(size_t) + ncap * sizeof(void *));
            memcpy(nhdr + 1, l->items, cap * sizeof(void *));
            nhdr[0] = ncap;
            l->items = (void **)(nhdr + 1);
        }
    }
    l->items[l->count++] = item;
}

void *ptrlist_pop(PtrList *l) {
    if (l->count == 0) return NULL;
    return l->items[--l->count];
}

/* ------------------------------------------------------------------ */
/* File IO                                                              */
/* ------------------------------------------------------------------ */

int read_entire_file(Arena *arena, const char *path, char **out_data, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return -1; }
    rewind(f);
    char *buf = (char *)arena_alloc(arena, (size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) return -1;
    buf[n] = '\0';
    *out_data = buf;
    *out_len = (size_t)n;
    return 0;
}

#if !defined(_WIN32) && !defined(_MSC_VER)
int read_entire_file_hashed(Arena *a, const char *path, char **out_data,
                            size_t *out_len, uint64_t *out_hash, FileSig *sig) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }
    size_t cap = (size_t)st.st_size + 1;
    char *buf = (char *)arena_alloc(a, cap);
    HashStream hs;
    hs_init(&hs);
    size_t off = 0;
    for (;;) {
        if (off == cap) {
            size_t ncap = cap * 2;
            buf = (char *)arena_resize(a, buf, cap, ncap);
            cap = ncap;
        }
        ssize_t got = read(fd, buf + off, cap - off);
        if (got < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (got == 0) break;
        if (out_hash) hs_update(&hs, buf + off, (size_t)got);
        off += (size_t)got;
    }
    close(fd);
    buf[off] = '\0';
    if (sig) {
        sig->size = (uint64_t)off;
#if defined(__APPLE__)
        sig->mtime_ns = (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
        sig->ctime_ns = (uint64_t)st.st_ctimespec.tv_sec * 1000000000ull + (uint64_t)st.st_ctimespec.tv_nsec;
#else
        sig->mtime_ns = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
        sig->ctime_ns = (uint64_t)st.st_ctim.tv_sec * 1000000000ull + (uint64_t)st.st_ctim.tv_nsec;
#endif
        sig->inode = (uint64_t)st.st_ino;
    }
    *out_data = buf;
    *out_len = off;
    if (out_hash) *out_hash = hs_final(&hs);
    return 0;
}
#else
int read_entire_file_hashed(Arena *a, const char *path, char **out_data,
                            size_t *out_len, uint64_t *out_hash, FileSig *sig) {
    if (read_entire_file(a, path, out_data, out_len) != 0) return -1;
    if (out_hash) *out_hash = zag_hash64(*out_data, *out_len);
    if (sig) file_signature(path, sig);
    return 0;
}
#endif

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

static _Thread_local unsigned char *g_hash_buf;
static _Thread_local size_t g_hash_cap;

void hash_file_fast_release(void) {
    free(g_hash_buf);
    g_hash_buf = NULL;
    g_hash_cap = 0;
}

bool file_signature(const char *path, FileSig *out) {
#if defined(_WIN32)
    HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION bh;
    FILE_BASIC_INFO bi;
    BOOL have_bh = GetFileInformationByHandle(h, &bh);
    BOOL have_bi = GetFileInformationByHandleEx(h, FileBasicInfo, &bi, sizeof bi);
    CloseHandle(h);
    if (!have_bh) return false;
    out->size = ((uint64_t)bh.nFileSizeHigh << 32) | bh.nFileSizeLow;
    out->mtime_ns = (((uint64_t)bh.ftLastWriteTime.dwHighDateTime << 32) |
                     bh.ftLastWriteTime.dwLowDateTime) * 100ull;
    /* ChangeTime is the Windows equivalent of POSIX ctime; it moves when the
     * file content or metadata changes and is not reset by SetFileTime. */
    out->ctime_ns = have_bi ? (uint64_t)bi.ChangeTime.QuadPart * 100ull : out->mtime_ns;
    out->inode = ((uint64_t)bh.nFileIndexHigh << 32) | bh.nFileIndexLow;
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    out->size = (uint64_t)st.st_size;
#if defined(__APPLE__)
    out->mtime_ns = (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
    out->ctime_ns = (uint64_t)st.st_ctimespec.tv_sec * 1000000000ull + (uint64_t)st.st_ctimespec.tv_nsec;
#else
    out->mtime_ns = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
    out->ctime_ns = (uint64_t)st.st_ctim.tv_sec * 1000000000ull + (uint64_t)st.st_ctim.tv_nsec;
#endif
    out->inode = (uint64_t)st.st_ino;
    return true;
#endif
}

int hash_file_fast(const char *path, uint64_t *out_hash, size_t *out_size) {
    /* Reads until EOF instead of stat-ing first: one less syscall per file,
     * which matters when a warm check hashes thousands of small sources. The
     * buffer is thread-local and reused, so repeated calls do not allocate. */
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    if (g_hash_cap < 65536) {
        unsigned char *nb = (unsigned char *)realloc(g_hash_buf, 65536);
        if (!nb) { close(fd); return -1; }
        g_hash_buf = nb;
        g_hash_cap = 65536;
    }
    size_t off = 0;
    for (;;) {
        if (off == g_hash_cap) {
            size_t ncap = g_hash_cap * 2;
            unsigned char *nb = (unsigned char *)realloc(g_hash_buf, ncap);
            if (!nb) { close(fd); return -1; }
            g_hash_buf = nb;
            g_hash_cap = ncap;
        }
        ssize_t got = read(fd, g_hash_buf + off, g_hash_cap - off);
        if (got < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (got == 0) break;
        off += (size_t)got;
    }
    close(fd);
    *out_hash = zag_hash64(g_hash_buf, off);
    if (out_size) *out_size = off;
    return 0;
}
#else
void hash_file_fast_release(void) {}

bool file_signature(const char *path, FileSig *out) {
#if defined(_WIN32)
    HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION bh;
    FILE_BASIC_INFO bi;
    BOOL have_bh = GetFileInformationByHandle(h, &bh);
    BOOL have_bi = GetFileInformationByHandleEx(h, FileBasicInfo, &bi, sizeof bi);
    CloseHandle(h);
    if (!have_bh) return false;
    out->size = ((uint64_t)bh.nFileSizeHigh << 32) | bh.nFileSizeLow;
    out->mtime_ns = (((uint64_t)bh.ftLastWriteTime.dwHighDateTime << 32) |
                     bh.ftLastWriteTime.dwLowDateTime) * 100ull;
    /* ChangeTime is the Windows equivalent of POSIX ctime; it moves when the
     * file content or metadata changes and is not reset by SetFileTime. */
    out->ctime_ns = have_bi ? (uint64_t)bi.ChangeTime.QuadPart * 100ull : out->mtime_ns;
    out->inode = ((uint64_t)bh.nFileIndexHigh << 32) | bh.nFileIndexLow;
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    out->size = (uint64_t)st.st_size;
#if defined(__APPLE__)
    out->mtime_ns = (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
    out->ctime_ns = (uint64_t)st.st_ctimespec.tv_sec * 1000000000ull + (uint64_t)st.st_ctimespec.tv_nsec;
#else
    out->mtime_ns = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
    out->ctime_ns = (uint64_t)st.st_ctim.tv_sec * 1000000000ull + (uint64_t)st.st_ctim.tv_nsec;
#endif
    out->inode = (uint64_t)st.st_ino;
    return true;
#endif
}

int hash_file_fast(const char *path, uint64_t *out_hash, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return -1; }
    rewind(f);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(buf); return -1; }
    *out_hash = zag_hash64(buf, (size_t)n);
    if (out_size) *out_size = (size_t)n;
    free(buf);
    return 0;
}
#endif

int write_entire_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t put = fwrite(data, 1, len, f);
    int rc = fclose(f);
    if (put != len || rc != 0) return -1;
    return 0;
}

int file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f) { fclose(f); return 1; }
    return 0;
}

uint64_t file_size_bytes(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long n = ftell(f);
    fclose(f);
    return n > 0 ? (uint64_t)n : 0;
}

int dir_exists(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 1;
    return 0;
}

int mkdir_p(const char *path) {
    char tmp[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
#ifdef _WIN32
        bool sep = (*p == '/' || *p == '\\');
#else
        bool sep = (*p == '/');
#endif
        if (sep) {
            char saved = *p;
            *p = '\0';
            mkdir(tmp, 0755);
            *p = saved;
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Processes and recursive removal                                      */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
#include <process.h>
int run_program(char *const argv[], const char *stdout_path) {
    if (stdout_path) {
        /* _spawnvp cannot redirect, so this goes through cmd. cmd /c strips
         * the first and last quote of a line that begins with a quote, which
         * would mangle `"prog" > "out"` into `prog" > "out`. Wrapping the whole
         * line in one more pair keeps the inner quotes paired after that
         * stripping: ""prog" > "out"" becomes "prog" > "out". */
        StrBuf cmd;
        Arena *tmp = arena_create();
        sb_init(&cmd, tmp);
        sb_printf(&cmd, "\"");
        for (size_t i = 0; argv[i]; i++) sb_printf(&cmd, "%s\"%s\"", i ? " " : "", argv[i]);
        sb_printf(&cmd, " > \"%s\"\"", stdout_path);
        int rc = system(sb_cstr(&cmd));
        arena_destroy(tmp);
        return rc;
    }
    intptr_t rc = _spawnvp(_P_WAIT, argv[0], (const char *const *)argv);
    return rc < 0 ? -1 : (int)rc;
}
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>

int run_program(char *const argv[], const char *stdout_path) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (stdout_path) {
            int fd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) _exit(126);
            if (dup2(fd, STDOUT_FILENO) < 0) _exit(126);
            close(fd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}
#endif

int remove_tree(const char *path) {
    if (!path || !path[0]) return 0;
    if (!dir_exists(path)) {
        if (remove(path) != 0 && errno != ENOENT) return -1;
        return 0;
    }
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    char *pat = (char *)malloc(strlen(path) + 3);
    if (!pat) return -1;
    sprintf(pat, "%s/*", path);
    HANDLE h = FindFirstFileA(pat, &fd);
    free(pat);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char *child = (char *)malloc(strlen(path) + strlen(fd.cFileName) + 2);
            if (!child) break;
            sprintf(child, "%s/%s", path, fd.cFileName);
            remove_tree(child);
            free(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (!RemoveDirectoryA(path) && errno != ENOENT) return -1;
    return 0;
#else
    DIR *d = opendir(path);
    if (!d) return errno == ENOENT ? 0 : -1;
    int rc = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        size_t n = strlen(path) + strlen(de->d_name) + 2;
        char *child = (char *)malloc(n);
        if (!child) { rc = -1; break; }
        snprintf(child, n, "%s/%s", path, de->d_name);
        if (remove_tree(child) != 0) rc = -1;
        free(child);
    }
    closedir(d);
    if (rmdir(path) != 0 && errno != ENOENT) rc = -1;
    return rc;
#endif
}

/* ------------------------------------------------------------------ */
/* String helpers                                                       */
/* ------------------------------------------------------------------ */

bool str_ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    return strcmp(a, b) == 0;
}

char *path_join(Arena *a, const char *dir, const char *name) {
    if (!dir || !dir[0]) return arena_strdup(a, name);
    size_t dl = strlen(dir);
    StrBuf sb; sb_init(&sb, a);
    sb_putn(&sb, dir, dl);
    if (dl && dir[dl - 1] != '/'
#ifdef _WIN32
        && dir[dl - 1] != '\\'
#endif
    ) sb_putc(&sb, '/');
    sb_puts(&sb, name);
    return arena_strdup(a, sb_cstr(&sb));
}

char *path_dirname(Arena *a, const char *path) {
    if (!path) return arena_strdup(a, ".");
    const char *sep = strrchr(path, '/');
#ifdef _WIN32
    const char *bs = strrchr(path, '\\');
    if (bs && (!sep || bs > sep)) sep = bs;
#endif
    if (!sep) return arena_strdup(a, ".");
    size_t n = (size_t)(sep - path);
    if (n == 0) n = 1;   /* "/file" or "\\file" keeps the root */
    return arena_strndup(a, path, n);
}

const char *path_basename(const char *path) {
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *bs = strrchr(path, '\\');
    if (bs && (!slash || bs > slash)) slash = bs;
#endif
    return slash ? slash + 1 : path;
}

const char *path_extension(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot ? dot : "";
}

bool str_has_suffix(const char *s, const char *suffix) {
    size_t ls = strlen(s), lt = strlen(suffix);
    if (lt > ls) return false;
    return memcmp(s + ls - lt, suffix, lt) == 0;
}

int str_replace_all(StrBuf *out, const char *s, const char *from, const char *to) {
    int count = 0;
    size_t fl = strlen(from);
    const char *p = s;
    for (;;) {
        const char *hit = strstr(p, from);
        if (!hit) { sb_putn(out, p, strlen(p)); break; }
        sb_putn(out, p, (size_t)(hit - p));
        sb_puts(out, to);
        p = hit + fl;
        count++;
    }
    return count;
}
