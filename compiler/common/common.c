/* common.c - arena allocator, string buffers, lists, file IO. */
#define _POSIX_C_SOURCE 200809L
#include "common.h"

#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif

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
    return c;
}

Arena *arena_create(void) {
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
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) { va_end(ap2); return arena_strdup(a, ""); }
    char *buf = (char *)arena_alloc(a, (size_t)need + 1);
    vsnprintf(buf, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    return buf;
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

char *arena_intern(Arena *a, const char *s, size_t n) {
    StrMap *m = (StrMap *)a->intern;
    if (!m) {
        m = (StrMap *)arena_calloc(a, sizeof(StrMap));
        strmap_init(m, a);
        a->intern = m;
    }
    void *hit = strmap_get(m, s, n);
    if (hit) return (char *)hit;
    char *copy = arena_strndup(a, s, n);
    strmap_put(m, copy, n, copy);
    return copy;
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
    uint64_t h = zag_hash64(key, klen);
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

bool strmap_put(StrMap *m, const char *key, size_t klen, void *val) {
    if (m->cap == 0 || (m->count + 1) * 4 >= m->cap * 3)
        strmap_rehash(m, m->cap ? m->cap * 2 : 16);
    uint64_t h = zag_hash64(key, klen);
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

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

int hash_file_fast(const char *path, uint64_t *out_hash, size_t *out_size) {
    static _Thread_local unsigned char *buf;
    static _Thread_local size_t cap;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) { close(fd); return -1; }
    size_t n = (size_t)st.st_size;
    if (n > cap) {
        unsigned char *nb = (unsigned char *)realloc(buf, n ? n : 1);
        if (!nb) { close(fd); return -1; }
        buf = nb;
        cap = n ? n : 1;
    }
    size_t off = 0;
    while (off < n) {
        ssize_t got = read(fd, buf + off, n - off);
        if (got < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (got == 0) break;
        off += (size_t)got;
    }
    close(fd);
    if (off != n) return -1;
    *out_hash = zag_hash64(buf, n);
    if (out_size) *out_size = n;
    return 0;
}
#else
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
