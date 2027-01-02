/* cache.c - persistent content-addressed incremental cache (see cache.h). */
#define _POSIX_C_SOURCE 200809L
#include "cache.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

#include <sys/stat.h>
#include <sys/types.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------------ */
/* little-endian encoding helpers                                       */
/* ------------------------------------------------------------------ */

/* Fields are written directly into the buffer: the interface encoder emits
 * millions of these on large projects and sb_putn would copy twice. */
static void put8(StrBuf *b, uint8_t v) {
    sb_reserve(b, 1);
    b->data[b->len++] = (char)v;
    b->data[b->len] = '\0';
}

static void put32(StrBuf *b, uint32_t v) {
    sb_reserve(b, 4);
    unsigned char *p = (unsigned char *)b->data + b->len;
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
    b->len += 4;
    b->data[b->len] = '\0';
}

static void put64(StrBuf *b, uint64_t v) {
    sb_reserve(b, 8);
    unsigned char *p = (unsigned char *)b->data + b->len;
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)(v >> (8 * i));
    b->len += 8;
    b->data[b->len] = '\0';
}

static void put_str(StrBuf *b, const char *s) {
    size_t n = s ? strlen(s) : 0;
    put32(b, (uint32_t)n);
    if (n) sb_putn(b, s, n);
}

typedef struct {
    const unsigned char *p;
    size_t len;
    size_t pos;
    bool ok;
} Cur;

static uint8_t get8(Cur *c) {
    if (c->pos + 1 > c->len) { c->ok = false; return 0; }
    return c->p[c->pos++];
}

static uint32_t get32(Cur *c) {
    if (c->pos + 4 > c->len) { c->ok = false; return 0; }
    uint32_t v = (uint32_t)c->p[c->pos] | ((uint32_t)c->p[c->pos + 1] << 8) |
                 ((uint32_t)c->p[c->pos + 2] << 16) | ((uint32_t)c->p[c->pos + 3] << 24);
    c->pos += 4;
    return v;
}

static uint64_t get64(Cur *c) {
    if (c->pos + 8 > c->len) { c->ok = false; return 0; }
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)c->p[c->pos + (size_t)i] << (8 * i);
    c->pos += 8;
    return v;
}

static char *get_str(Cur *c, Arena *a) {
    uint32_t n = get32(c);
    if (!c->ok || c->pos + n > c->len) { c->ok = false; return NULL; }
    char *s = NULL;
    if (a) s = arena_strndup(a, (const char *)c->p + c->pos, n);
    c->pos += n;
    return s;
}

/* ------------------------------------------------------------------ */
/* type and interface encoding                                          */
/* ------------------------------------------------------------------ */

static void enc_type(StrBuf *b, Type *t) {
    if (!t) { put8(b, 0); return; }
    switch (t->kind) {
    case TY_VOID:  put8(b, 1); break;
    case TY_BOOL:  put8(b, 2); break;
    case TY_INT:   put8(b, 3); put8(b, t->is_signed ? 1 : 0); put8(b, (uint8_t)t->bits); break;
    case TY_FLOAT: put8(b, 4); put8(b, (uint8_t)t->bits); break;
    case TY_STR:   put8(b, 5); break;
    case TY_PTR:   put8(b, 6); put8(b, t->ptr_mut ? 1 : 0); enc_type(b, t->pointee); break;
    case TY_ARRAY: put8(b, 7); put64(b, t->arr_len); enc_type(b, t->elem); break;
    case TY_STRUCT:
        put8(b, 8);
        if (t->sdecl)
            put_str(b, t->sdecl->qualname ? t->sdecl->qualname : t->sdecl->name);
        else
            put_str(b, t->name_hint ? t->name_hint : "?");
        break;
    }
}

static Type *dec_type(Cur *c, Arena *a, Sem *s, StrMap *local) {
    uint8_t k = get8(c);
    if (!c->ok) return NULL;
    switch (k) {
    case 0: return NULL;
    case 1: return ty_void();
    case 2: return ty_bool();
    case 3: {
        uint8_t sg = get8(c), bits = get8(c);
        switch (bits) {
        case 8:  return sg ? ty_i8() : ty_u8();
        case 16: return sg ? ty_i16() : ty_u16();
        case 32: return sg ? ty_i32() : ty_u32();
        case 64: return sg ? ty_i64() : ty_u64();
        default: c->ok = false; return NULL;
        }
    }
    case 4: {
        uint8_t bits = get8(c);
        return bits == 32 ? ty_f32() : ty_f64();
    }
    case 5: return ty_str();
    case 6: {
        uint8_t mut = get8(c);
        Type *pointee = dec_type(c, a, s, local);
        if (!c->ok || !pointee) return NULL;
        return ty_ptr(a, pointee, mut != 0);
    }
    case 7: {
        uint64_t n = get64(c);
        Type *elem = dec_type(c, a, s, local);
        if (!c->ok || !elem) return NULL;
        return ty_array(a, elem, n);
    }
    case 8: {
        char *name = get_str(c, a);
        if (!c->ok || !name) return NULL;
        StructDecl *sd = (StructDecl *)strmap_get_cstr(local, name);
        if (!sd) sd = sem_find_struct(s, name);
        if (!sd) { c->ok = false; return NULL; }
        return ty_struct(a, sd);
    }
    default:
        c->ok = false;
        return NULL;
    }
}

static void skip_type(Cur *c) {
    uint8_t k = get8(c);
    switch (k) {
    case 6: skip_type(c); break;
    case 7: (void)get64(c); skip_type(c); break;
    case 8: (void)get_str(c, NULL); break;
    case 3: (void)get8(c); (void)get8(c); break;
    case 4: (void)get8(c); break;
    default: break;
    }
}

static int cmp_name_ptr(const void *a, const void *b) {
    const FnDecl *fa = *(FnDecl *const *)a;
    const FnDecl *fb = *(FnDecl *const *)b;
    return strcmp(fa->name, fb->name);
}

static int cmp_struct_ptr(const void *a, const void *b) {
    const StructDecl *sa = *(StructDecl *const *)a;
    const StructDecl *sb = *(StructDecl *const *)b;
    return strcmp(sa->name, sb->name);
}

/* Canonical interface bytes: sorted declarations, no source locations. */
static void encode_interface(Arena *a, Module *m, StrBuf *b) {
    StructDecl **ss = (StructDecl **)arena_alloc(a, (m->nstructs ? m->nstructs : 1) * sizeof(StructDecl *));
    for (size_t i = 0; i < m->nstructs; i++) ss[i] = m->structs[i];
    qsort(ss, m->nstructs, sizeof(StructDecl *), cmp_struct_ptr);
    put32(b, (uint32_t)m->nstructs);
    for (size_t i = 0; i < m->nstructs; i++) {
        StructDecl *sd = ss[i];
        put_str(b, sd->name);
        put32(b, (uint32_t)sd->nfields);
        for (size_t j = 0; j < sd->nfields; j++) {
            put_str(b, sd->fields[j]->name);
            enc_type(b, sd->fields[j]->ty);
        }
    }
    FnDecl **fs = (FnDecl **)arena_alloc(a, (m->nfns ? m->nfns : 1) * sizeof(FnDecl *));
    for (size_t i = 0; i < m->nfns; i++) fs[i] = m->fns[i];
    qsort(fs, m->nfns, sizeof(FnDecl *), cmp_name_ptr);
    put32(b, (uint32_t)m->nfns);
    for (size_t i = 0; i < m->nfns; i++) {
        FnDecl *fd = fs[i];
        put_str(b, fd->name);
        put8(b, fd->is_extern ? 1 : 0);
        put32(b, (uint32_t)fd->nparams);
        for (size_t j = 0; j < fd->nparams; j++) enc_type(b, fd->params[j]->ty);
        enc_type(b, fd->ret);
    }
}

static int cmp_dep(const void *a, const void *b) {
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

uint64_t cache_merkle_hash(Arena *a, Module *m, uint64_t bytes_hash) {
    uint64_t h = bytes_hash;
    size_t n = m->nimports;
    const char **names = (const char **)arena_alloc(a, (n ? n : 1) * sizeof(char *));
    for (size_t i = 0; i < n; i++) names[i] = m->imports[i];
    qsort(names, n, sizeof(char *), cmp_dep);
    h = zag_hash_mix(h, n);
    const char *prev = NULL;
    for (size_t i = 0; i < n; i++) {
        if (prev && strcmp(prev, names[i]) == 0) continue;
        h = zag_hash_mix(h, zag_hash64(names[i], strlen(names[i])));
        /* find the matching import hash (names are unique per module) */
        for (size_t j = 0; j < m->nimports; j++) {
            if (strcmp(m->imports[j], names[i]) == 0) {
                h = zag_hash_mix(h, m->import_hashes ? m->import_hashes[j] : 0);
                break;
            }
        }
        prev = names[i];
    }
    return h;
}

uint64_t cache_encode_interface(Arena *a, Module *m, StrBuf *out) {
    sb_init(out, a);
    encode_interface(a, m, out);
    return zag_hash64(out->data ? out->data : "", out->len);
}

void cache_interface_hashes(Arena *a, Module *m, uint64_t *bytes_hash,
                            uint64_t *merkle_hash) {
    ArenaMark mark = arena_mark(a);
    StrBuf b;
    uint64_t bh = cache_encode_interface(a, m, &b);
    if (bytes_hash) *bytes_hash = bh;
    if (merkle_hash) *merkle_hash = cache_merkle_hash(a, m, bh);
    arena_release(a, mark);
}

uint64_t cache_interface_hash(Arena *a, Module *m) {
    uint64_t h = 0;
    cache_interface_hashes(a, m, NULL, &h);
    return h;
}

uint64_t cache_body_fingerprint(uint64_t content_hash, uint64_t iface_hash,
                                uint64_t tag_hash, uint64_t context_hash) {
    uint64_t h = zag_hash_mix(tag_hash, content_hash);
    h = zag_hash_mix(h, iface_hash);
    h = zag_hash_mix(h, context_hash);
    h = zag_hash_mix(h, 0xB0D1E5ull);
    return h;
}

/* ------------------------------------------------------------------ */
/* cache database                                                       */
/* ------------------------------------------------------------------ */

static char *default_cache_dir(Arena *a, const char *root_file) {
    const char *env = getenv("ZAG_CACHE_DIR");
    if (env && env[0]) return arena_strdup(a, env);
    if (!root_file || !root_file[0]) return arena_strdup(a, ".zag-cache");
    char *dir = path_dirname(a, root_file);
    return path_join(a, dir, ".zag-cache");
}

CacheDB *cache_open(Arena *arena, const char *root_file, bool enabled,
                    const char *dir_override, const char *tag) {
    CacheDB *db = (CacheDB *)arena_calloc(arena, sizeof(CacheDB));
    db->arena = arena;
    db->enabled = enabled;
    db->tag = tag ? tag : "";
    db->tag_hash = zag_hash64(db->tag, strlen(db->tag));
    db->dir = dir_override && dir_override[0] ? arena_strdup(arena, dir_override)
                                              : default_cache_dir(arena, root_file);
    strmap_init(&db->entries, arena);
    return db;
}

static char *shard_path(Arena *a, CacheDB *db, size_t idx) {
    return arena_sprintf(a, "%s/s%03u.zic", db->dir, (unsigned)idx);
}

/* Reads exactly `len` bytes at `off`. Used to fetch a single entry out of a
 * shard without reading the whole shard. */
static int read_range(const char *path, size_t off, size_t len, Arena *a,
                      char **out) {
    *out = NULL;
    if (len == 0) return -1;
#if defined(_WIN32)
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char *buf = (char *)arena_alloc(a, len + 1);
    if (fseek(f, (long)off, SEEK_SET) != 0) { fclose(f); return -1; }
    size_t got = fread(buf, 1, len, f);
    fclose(f);
    if (got != len) return -1;
#else
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    char *buf = (char *)arena_alloc(a, len + 1);
    size_t done = 0;
    while (done < len) {
        ssize_t r = pread(fd, buf + done, len - done, (off_t)(off + done));
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            close(fd);
            return -1;
        }
        done += (size_t)r;
    }
    close(fd);
#endif
    buf[len] = '\0';
    *out = buf;
    return 0;
}

/* Builds the on-disk index of a shard once per run: path -> entry range. The
 * shard bytes are read into a scratch arena and released immediately, so only
 * the index (a few hundred bytes per module) stays resident. */
static Shard *shard_index(CacheDB *db, size_t idx) {
    Shard *sh = &db->shards[idx];
    if (sh->indexed) return sh;
    sh->indexed = true;
    strmap_init(&sh->by_path, db->arena);
    sh->loaded = false;
    sh->on_disk_bytes = 0;
    sh->live_bytes = 0;

    Arena *tmp = arena_create();
    char *data = NULL;
    size_t n = 0;
    if (read_entire_file(tmp, shard_path(tmp, db, idx), &data, &n) != 0) {
        arena_destroy(tmp);
        return sh;
    }
    sh->loaded = true;
    sh->on_disk_bytes = n;
    size_t off = 0;
    while (off + 4 <= n) {
        uint32_t len = 0;
        memcpy(&len, data + off, 4);
        if (len < 8 || (size_t)len > n - off - 4) break;   /* torn tail */
        const unsigned char *raw = (const unsigned char *)data + off + 4;
        Cur c = {raw, len, 0, true};
        if (get32(&c) != 0x5A414743u || get32(&c) != ZAG_CACHE_FORMAT) break;
        char *tag = get_str(&c, tmp);
        char *spath = get_str(&c, tmp);
        uint64_t ch = get64(&c);
        if (!c.ok || !tag || !spath) break;
        if (strcmp(tag, db->tag) != 0) break;
        size_t plen = strlen(spath);
        ShardSlot *slot = (ShardSlot *)strmap_get(&sh->by_path, spath, plen);
        if (!slot) {
            slot = (ShardSlot *)arena_calloc(db->arena, sizeof(ShardSlot));
            strmap_put(&sh->by_path, arena_strndup(db->arena, spath, plen), plen, slot);
        }
        slot->off = off + 4;
        slot->len = len;
        slot->content_hash = ch;
        sh->live_bytes += len;
        off += 4 + len;
    }
    arena_destroy(tmp);
    return sh;
}

CacheEntry *cache_lookup(CacheDB *db, const char *path, uint64_t content_hash) {
    if (!db->enabled) return NULL;
    db->stats.lookups++;
    uint64_t h = zag_hash64(path, strlen(path));
    Shard *sh = shard_index(db, (size_t)(h & (ZAG_CACHE_SHARDS - 1)));
    if (!sh->loaded) { db->stats.misses++; return NULL; }
    ShardSlot *slot = (ShardSlot *)strmap_get(&sh->by_path, path, strlen(path));
    if (!slot) { db->stats.misses++; return NULL; }
    if (slot->content_hash != content_hash) { db->stats.misses++; return NULL; }

    char *data = NULL;
    size_t n = slot->len;
    if (read_range(shard_path(db->arena, db, (size_t)(h & (ZAG_CACHE_SHARDS - 1))),
                   slot->off, slot->len, db->arena, &data) != 0) {
        db->stats.corrupt++;
        return NULL;
    }
    if (n < 8 + 4 + 4 + 8) { db->stats.corrupt++; return NULL; }

    /* verify the trailing checksum over everything before it */
    Cur c = {(const unsigned char *)data, n, 0, true};
    uint64_t want = 0;
    for (int i = 0; i < 8; i++) want |= (uint64_t)(unsigned char)data[n - 8 + (size_t)i] << (8 * i);
    uint64_t got = zag_hash64(data, n - 8);
    if (want != got) { db->stats.corrupt++; return NULL; }

    CacheEntry *e = (CacheEntry *)arena_calloc(db->arena, sizeof(CacheEntry));
    e->raw = (const unsigned char *)data;
    e->raw_len = n;

    uint32_t magic = get32(&c);
    uint32_t fmt = get32(&c);
    if (magic != 0x5A414743u || fmt != ZAG_CACHE_FORMAT) { db->stats.corrupt++; return NULL; }
    char *tag = get_str(&c, db->arena);
    char *spath = get_str(&c, db->arena);
    e->content_hash = get64(&c);
    e->iface_hash = get64(&c);
    e->iface_bytes_hash = get64(&c);
    e->context_hash = get64(&c);
    e->body_valid = get8(&c) != 0;
    e->body_ok = get8(&c) != 0;
    e->body_capped = get8(&c) != 0;
    e->body_fingerprint = get64(&c);
    uint32_t nimp = get32(&c);
    if (!c.ok || nimp > 100000) { db->stats.corrupt++; return NULL; }
    e->imports = (char **)arena_alloc(db->arena, (nimp ? nimp : 1) * sizeof(char *));
    e->import_hashes = (uint64_t *)arena_alloc(db->arena, (nimp ? nimp : 1) * sizeof(uint64_t));
    e->nimports = nimp;
    for (uint32_t i = 0; i < nimp; i++) {
        e->imports[i] = get_str(&c, db->arena);
        e->import_hashes[i] = get64(&c);
    }
    uint32_t nd = get32(&c);
    if (!c.ok || nd > 100000) { db->stats.corrupt++; return NULL; }
    e->diags = (DiagEntry *)arena_alloc(db->arena, (nd ? nd : 1) * sizeof(DiagEntry));
    e->ndiags = nd;
    for (uint32_t i = 0; i < nd; i++) {
        DiagEntry *de = &e->diags[i];
        memset(de, 0, sizeof *de);
        de->kind = (DiagKind)get8(&c);
        uint32_t line = get32(&c), col = get32(&c);
        char *file = get_str(&c, db->arena);
        char *msg = get_str(&c, db->arena);
        uint8_t has_hint = get8(&c);
        char *hint = has_hint ? get_str(&c, db->arena) : NULL;
        de->loc = loc_make(file, (int)line, (int)col);
        de->msg = msg;
        de->hint = hint;
    }
    uint32_t iface_len = get32(&c);
    if (!c.ok || c.pos + iface_len > c.len) { db->stats.corrupt++; return NULL; }
    e->iface_off = c.pos;
    e->iface_len = iface_len;
    c.pos += iface_len;
    uint32_t meta_len = get32(&c);
    if (!c.ok || c.pos + meta_len > c.len) { db->stats.corrupt++; return NULL; }
    e->meta_off = c.pos;
    e->meta_len = meta_len;
    c.pos += meta_len;

    if (!c.ok) { db->stats.corrupt++; return NULL; }
    if (!tag || strcmp(tag, db->tag) != 0) { db->stats.misses++; return NULL; }
    if (!spath || strcmp(spath, path) != 0) { db->stats.corrupt++; return NULL; }
    if (e->content_hash != content_hash) { db->stats.misses++; return NULL; }
    e->valid = true;
    e->path = spath;
    e->tag = tag;
    db->stats.hits++;
    return e;
}

/* ---- materialization --------------------------------------------- */

bool cache_materialize(CacheDB *db, CacheEntry *e, Module *m, Sem *s) {
    (void)db;
    Arena *a = s->arena;
    types_init(a);

    /* meta: locations in canonical (sorted) order, consumed by index */
    Cur mc = {e->raw + e->meta_off, e->meta_len, 0, true};
    uint32_t ns = get32(&mc);
    Loc *slocs = (Loc *)arena_alloc(a, (ns ? ns : 1) * sizeof(Loc));
    for (uint32_t i = 0; i < ns && mc.ok; i++) {
        (void)get_str(&mc, a);
        uint32_t line = get32(&mc), col = get32(&mc);
        char *file = get_str(&mc, a);
        slocs[i] = loc_make(file, (int)line, (int)col);
    }
    uint32_t nf = get32(&mc);
    Loc *flocs = (Loc *)arena_alloc(a, (nf ? nf : 1) * sizeof(Loc));
    for (uint32_t i = 0; i < nf && mc.ok; i++) {
        (void)get_str(&mc, a);
        uint32_t line = get32(&mc), col = get32(&mc);
        char *file = get_str(&mc, a);
        flocs[i] = loc_make(file, (int)line, (int)col);
    }
    if (!mc.ok) return false;

    Cur c = {e->raw + e->iface_off, e->iface_len, 0, true};

    /* pass 1: struct placeholders (self-references) */
    StrMap local;
    strmap_init(&local, a);
    uint32_t nstructs = get32(&c);
    if (!c.ok || nstructs > 1000000) return false;
    StructDecl **sds = (StructDecl **)arena_alloc(a, (nstructs ? nstructs : 1) * sizeof(StructDecl *));
    for (uint32_t i = 0; i < nstructs; i++) {
        char *name = get_str(&c, a);
        if (!c.ok || !name) return false;
        StructDecl *sd = (StructDecl *)arena_calloc(a, sizeof(StructDecl));
        sd->name = name;
        sd->qualname = m->is_root ? name : arena_concat3(a, m->name, ".", name);
        sd->loc = i < ns ? slocs[i] : loc_make(NULL, 0, 0);
        uint32_t nfields = get32(&c);
        if (!c.ok || nfields > 1000000) return false;
        sd->fields = (FieldDecl **)arena_alloc(a, (nfields ? nfields : 1) * sizeof(FieldDecl *));
        sd->nfields = nfields;
        for (uint32_t j = 0; j < nfields; j++) {
            FieldDecl *f = (FieldDecl *)arena_calloc(a, sizeof(FieldDecl));
            f->name = get_str(&c, a);
            f->loc = sd->loc;
            sd->fields[j] = f;
            skip_type(&c);
        }
        if (!c.ok) return false;
        sds[i] = sd;
        strmap_put(&local, name, strlen(name), sd);
    }

    /* pass 2: struct field types */
    c.pos = 0;
    (void)get32(&c);
    for (uint32_t i = 0; i < nstructs; i++) {
        StructDecl *sd = sds[i];
        (void)get_str(&c, a);
        uint32_t nfields = get32(&c);
        for (uint32_t j = 0; j < nfields; j++) {
            (void)get_str(&c, a);
            Type *t = dec_type(&c, a, s, &local);
            if (!c.ok || !t) return false;
            sd->fields[j]->ty = t;
        }
        sd->resolved = true;
        sd->sema_type = ty_struct(a, sd);
    }

    /* functions */
    uint32_t nfns = get32(&c);
    if (!c.ok || nfns > 1000000) return false;
    FnDecl **fds = (FnDecl **)arena_alloc(a, (nfns ? nfns : 1) * sizeof(FnDecl *));
    for (uint32_t i = 0; i < nfns; i++) {
        FnDecl *fd = (FnDecl *)arena_calloc(a, sizeof(FnDecl));
        fd->name = get_str(&c, a);
        if (!c.ok || !fd->name) return false;
        fd->qualname = m->is_root ? fd->name : arena_concat3(a, m->name, ".", fd->name);
        fd->is_extern = get8(&c) != 0;
        uint32_t np = get32(&c);
        if (!c.ok || np > 1000000) return false;
        fd->params = (Param **)arena_alloc(a, (np ? np : 1) * sizeof(Param *));
        fd->nparams = np;
        for (uint32_t j = 0; j < np; j++) {
            Param *pm = (Param *)arena_calloc(a, sizeof(Param));
            pm->name = "";
            pm->loc = i < nf ? flocs[i] : loc_make(NULL, 0, 0);
            pm->ty = dec_type(&c, a, s, &local);
            if (!c.ok || !pm->ty) return false;
            fd->params[j] = pm;
        }
        fd->ret = dec_type(&c, a, s, &local);
        if (!c.ok) return false;
        fd->loc = i < nf ? flocs[i] : loc_make(NULL, 0, 0);
        fds[i] = fd;
    }

    m->structs = sds;
    m->nstructs = nstructs;
    m->structs_cap = nstructs;
    m->fns = fds;
    m->nfns = nfns;
    m->fns_cap = nfns;
    m->from_cache = true;
    m->content_hash = e->content_hash;
    m->iface_hash = e->iface_hash;
    return true;
}

/* ---- writing ------------------------------------------------------ */

/* Entries are self-validating (the last field is a hash of everything above
 * it), so a torn append is detected on read and the entry is recomputed.
 * Entries are buffered per shard and the shard is rewritten once at the end of
 * the run: one file creation per shard instead of one per module. */
static void shard_flush(CacheDB *db, size_t idx);

bool cache_write(CacheDB *db, Module *m, bool body_valid, bool body_ok,
                 bool body_capped, DiagEntry *diags, size_t ndiags,
                 uint64_t context_hash, const char *iface_in, size_t iface_len_in,
                 uint64_t iface_bytes_hash) {
    if (!db->enabled) return false;
    ArenaMark mark = arena_mark(db->arena);
    Arena *a = db->arena;

    StrBuf iface;
    if (!iface_in) {
        iface_bytes_hash = cache_encode_interface(a, m, &iface);
    } else {
        iface.data = (char *)iface_in;
        iface.len = iface_len_in;
        iface.cap = iface_len_in;
        iface.arena = NULL;
    }

    /* meta: source locations in the same canonical order */
    StrBuf meta;
    sb_init(&meta, a);
    StructDecl **ss = (StructDecl **)arena_alloc(a, (m->nstructs ? m->nstructs : 1) * sizeof(StructDecl *));
    for (size_t i = 0; i < m->nstructs; i++) ss[i] = m->structs[i];
    qsort(ss, m->nstructs, sizeof(StructDecl *), cmp_struct_ptr);
    put32(&meta, (uint32_t)m->nstructs);
    for (size_t i = 0; i < m->nstructs; i++) {
        put_str(&meta, ss[i]->name);
        put32(&meta, (uint32_t)(ss[i]->loc.line < 0 ? 0 : ss[i]->loc.line));
        put32(&meta, (uint32_t)(ss[i]->loc.col < 0 ? 0 : ss[i]->loc.col));
        put_str(&meta, ss[i]->loc.file ? ss[i]->loc.file : "");
    }
    FnDecl **fs = (FnDecl **)arena_alloc(a, (m->nfns ? m->nfns : 1) * sizeof(FnDecl *));
    for (size_t i = 0; i < m->nfns; i++) fs[i] = m->fns[i];
    qsort(fs, m->nfns, sizeof(FnDecl *), cmp_name_ptr);
    put32(&meta, (uint32_t)m->nfns);
    for (size_t i = 0; i < m->nfns; i++) {
        put_str(&meta, fs[i]->name);
        put32(&meta, (uint32_t)(fs[i]->loc.line < 0 ? 0 : fs[i]->loc.line));
        put32(&meta, (uint32_t)(fs[i]->loc.col < 0 ? 0 : fs[i]->loc.col));
        put_str(&meta, fs[i]->loc.file ? fs[i]->loc.file : "");
    }

    StrBuf b;
    sb_init(&b, a);
    put32(&b, 0x5A414743u);   /* 'ZAGC' */
    put32(&b, ZAG_CACHE_FORMAT);
    put_str(&b, db->tag);
    put_str(&b, m->path ? m->path : "");
    put64(&b, m->content_hash);
    put64(&b, m->iface_hash);
    put64(&b, iface_bytes_hash);
    put64(&b, context_hash);
    put8(&b, body_valid ? 1 : 0);
    put8(&b, body_ok ? 1 : 0);
    put8(&b, body_capped ? 1 : 0);
    put64(&b, cache_body_fingerprint(m->content_hash, m->iface_hash, db->tag_hash, context_hash));
    put32(&b, (uint32_t)m->nimports);
    for (size_t i = 0; i < m->nimports; i++) {
        put_str(&b, m->imports[i]);
        put64(&b, m->import_hashes ? m->import_hashes[i] : 0);
    }
    put32(&b, (uint32_t)(body_valid ? ndiags : 0));
    if (body_valid) {
        for (size_t i = 0; i < ndiags; i++) {
            DiagEntry *de = &diags[i];
            put8(&b, (uint8_t)de->kind);
            put32(&b, (uint32_t)(de->loc.line < 0 ? 0 : de->loc.line));
            put32(&b, (uint32_t)(de->loc.col < 0 ? 0 : de->loc.col));
            put_str(&b, de->loc.file ? de->loc.file : "");
            put_str(&b, de->msg ? de->msg : "");
            put8(&b, de->hint ? 1 : 0);
            if (de->hint) put_str(&b, de->hint);
        }
    }
    put32(&b, (uint32_t)iface.len);
    sb_putn(&b, iface.data ? iface.data : "", iface.len);
    put32(&b, (uint32_t)meta.len);
    sb_putn(&b, meta.data ? meta.data : "", meta.len);
    put64(&b, zag_hash64(b.data ? b.data : "", b.len));

    bool ok = true;
    if (!db->dir_ready && mkdir_p(db->dir) != 0 && !dir_exists(db->dir)) {
        db->stats.write_errors++;
        ok = false;
    } else {
        db->dir_ready = true;
        uint64_t h = zag_hash64(m->path ? m->path : "", strlen(m->path ? m->path : ""));
        size_t idx = (size_t)(h & (ZAG_CACHE_SHARDS - 1));
        Shard *sh = shard_index(db, idx);
        const char *ep = m->path ? m->path : "";
        size_t plen = strlen(ep);
        if (!db->shard_arena) db->shard_arena = arena_create();
        if (sh->pending.data == NULL) {
            sb_init(&sh->pending, db->shard_arena);
            strmap_init(&sh->pending_path, db->shard_arena);
        }
        size_t at = sh->pending.len;
        put32(&sh->pending, (uint32_t)b.len);
        sb_putn(&sh->pending, b.data ? b.data : "", b.len);
        ShardSlot *slot = (ShardSlot *)strmap_get(&sh->pending_path, ep, plen);
        if (!slot) {
            slot = (ShardSlot *)arena_calloc(db->shard_arena, sizeof(ShardSlot));
            strmap_put(&sh->pending_path, arena_strndup(db->shard_arena, ep, plen), plen, slot);
        }
        slot->off = at + 4;
        slot->len = b.len;
        slot->content_hash = m->content_hash;
        sh->dirty = true;
        db->stats.writes++;
        /* Bound the per-run buffer: a shard that grows past the limit is
         * written out immediately and starts a fresh pending buffer. */
        if (sh->pending.len > ZAG_CACHE_SHARD_MAX) shard_flush(db, idx);
    }
    arena_release(db->arena, mark);
    return ok;
}

/* Rewrites one shard: entries already on disk whose path is not superseded by
 * this run, followed by the entries this run produced. The write goes to a
 * temporary file and is renamed, so a crash cannot leave a half shard. */
static void shard_flush(CacheDB *db, size_t idx) {
    Shard *sh = &db->shards[idx];
    if (!sh->dirty || sh->pending.len == 0) return;
    ArenaMark mark = arena_mark(db->arena);
    Arena *a = db->arena;

    if (mkdir_p(db->dir) != 0 && !dir_exists(db->dir)) {
        db->stats.write_errors++;
        arena_release(db->arena, mark);
        return;
    }
    StrBuf out;
    sb_init(&out, a);
    if (sh->loaded && sh->on_disk_bytes) {
        char *old = NULL;
        size_t n = 0;
        if (read_entire_file(a, shard_path(a, db, idx), &old, &n) == 0) {
            size_t off = 0;
            while (off + 4 <= n) {
                uint32_t len = 0;
                memcpy(&len, old + off, 4);
                if (len < 8 || (size_t)len > n - off - 4) break;
                const unsigned char *raw = (const unsigned char *)old + off + 4;
                Cur c = {raw, len, 0, true};
                if (get32(&c) != 0x5A414743u || get32(&c) != ZAG_CACHE_FORMAT) break;
                char *tag = get_str(&c, a);
                char *spath = get_str(&c, a);
                (void)get64(&c);   /* content hash: the entry checksum covers it */
                if (!c.ok || !tag || !spath) break;
                off += 4 + len;
                if (strcmp(tag, db->tag) != 0) continue;
                if (strmap_get(&sh->pending_path, spath, strlen(spath))) continue;
                put32(&out, len);
                sb_putn(&out, (const char *)raw, len);
            }
        }
    }
    sb_putn(&out, sh->pending.data, sh->pending.len);

    char *sp = shard_path(a, db, idx);
    char *tmp = arena_sprintf(a, "%s.tmp", sp);
    if (write_entire_file(tmp, out.data ? out.data : "", out.len) != 0) {
        db->stats.write_errors++;
    } else {
#if defined(_WIN32)
        remove(sp);
#endif
        if (rename(tmp, sp) != 0) {
            remove(tmp);
            db->stats.write_errors++;
        } else {
            sh->loaded = true;
            sh->on_disk_bytes = out.len;
            sh->indexed = false;      /* stale index: rebuilt on next lookup */
        }
    }
    sh->pending.len = 0;
    if (db->shard_arena) strmap_init(&sh->pending_path, db->shard_arena);
    sh->dirty = false;
    arena_release(db->arena, mark);
}

void cache_finish(CacheDB *db) {
    if (!db || !db->enabled) return;
    for (size_t i = 0; i < ZAG_CACHE_SHARDS; i++)
        if (db->shards[i].dirty) shard_flush(db, i);
    arena_destroy(db->shard_arena);
    db->shard_arena = NULL;
    for (size_t i = 0; i < ZAG_CACHE_SHARDS; i++) {
        db->shards[i].pending.data = NULL;
        db->shards[i].pending.len = db->shards[i].pending.cap = 0;
        db->shards[i].dirty = false;
    }
}

/* ---- manifest ----------------------------------------------------- */

static char *manifest_path(Arena *a, CacheDB *db) {
    return arena_sprintf(a, "%s/manifest.zic", db->dir);
}

bool cache_manifest_write(CacheDB *db, const char *root, bool complete,
                          uint64_t context_hash, const ManifestMod *mods,
                          size_t nmods, DiagEntry *diags, size_t ndiags) {
    if (!db->enabled) return false;
    ArenaMark mark = arena_mark(db->arena);
    Arena *a = db->arena;
    StrBuf b;
    sb_init(&b, a);
    put32(&b, 0x5A41474Du);   /* 'ZAGM' */
    put32(&b, ZAG_CACHE_FORMAT);
    put_str(&b, db->tag);
    put_str(&b, root ? root : "");
    put8(&b, complete ? 1 : 0);
    put64(&b, context_hash);
    put32(&b, (uint32_t)nmods);
    for (size_t i = 0; i < nmods; i++) {
        put_str(&b, mods[i].name ? mods[i].name : "");
        put_str(&b, mods[i].path);
        put64(&b, mods[i].content_hash);
        put64(&b, mods[i].iface_bytes_hash);
        put64(&b, mods[i].sig.size);
        put64(&b, mods[i].sig.mtime_ns);
        put64(&b, mods[i].sig.ctime_ns);
        put64(&b, mods[i].sig.inode);
        put32(&b, mods[i].diag_start);
        put32(&b, mods[i].diag_count);
        put32(&b, (uint32_t)mods[i].nimports);
        for (size_t j = 0; j < mods[i].nimports; j++) {
            put_str(&b, mods[i].imports[j]);
            put_str(&b, mods[i].dep_paths[j]);
        }
    }
    put32(&b, (uint32_t)ndiags);
    for (size_t i = 0; i < ndiags; i++) {
        DiagEntry *de = &diags[i];
        put8(&b, (uint8_t)de->kind);
        put32(&b, (uint32_t)(de->loc.line < 0 ? 0 : de->loc.line));
        put32(&b, (uint32_t)(de->loc.col < 0 ? 0 : de->loc.col));
        put_str(&b, de->loc.file ? de->loc.file : "");
        put_str(&b, de->msg ? de->msg : "");
        put8(&b, de->hint ? 1 : 0);
        if (de->hint) put_str(&b, de->hint);
    }
    put64(&b, zag_hash64(b.data ? b.data : "", b.len));

    if (!db->dir_ready && mkdir_p(db->dir) != 0 && !dir_exists(db->dir)) {
        db->stats.write_errors++;
        return false;
    }
    db->dir_ready = true;
    char *mp = manifest_path(a, db);
    char *tmp = arena_sprintf(a, "%s.tmp", mp);
    if (write_entire_file(tmp, b.data ? b.data : "", b.len) != 0) {
        db->stats.write_errors++;
        return false;
    }
#if defined(_WIN32)
    remove(mp);
#endif
    if (rename(tmp, mp) != 0) {
        remove(tmp);
        db->stats.write_errors++;
        arena_release(db->arena, mark);
        return false;
    }
    arena_release(db->arena, mark);
    return true;
}

bool cache_manifest_load(CacheDB *db, const char *root, Manifest *out) {
    memset(out, 0, sizeof *out);
    if (!db->enabled) return false;
    char *mp = manifest_path(db->arena, db);
    char *data = NULL;
    size_t n = 0;
    if (read_entire_file(db->arena, mp, &data, &n) != 0) return false;
    if (n < 8 + 4 + 4 + 8) return false;
    uint64_t want = 0;
    for (int i = 0; i < 8; i++) want |= (uint64_t)(unsigned char)data[n - 8 + (size_t)i] << (8 * i);
    if (want != zag_hash64(data, n - 8)) return false;

    Cur c = {(const unsigned char *)data, n, 0, true};
    if (get32(&c) != 0x5A41474Du || get32(&c) != ZAG_CACHE_FORMAT) return false;
    char *tag = get_str(&c, db->arena);
    char *rt = get_str(&c, db->arena);
    bool complete = get8(&c) != 0;
    uint64_t ctx = get64(&c);
    uint32_t nmods = get32(&c);
    if (!c.ok || nmods > 1000000) return false;
    ManifestMod *mods = (ManifestMod *)arena_alloc(db->arena, (nmods ? nmods : 1) * sizeof(ManifestMod));
    for (uint32_t i = 0; i < nmods; i++) {
        mods[i].name = get_str(&c, db->arena);
        mods[i].path = get_str(&c, db->arena);
        mods[i].content_hash = get64(&c);
        mods[i].iface_bytes_hash = get64(&c);
        mods[i].sig.size = get64(&c);
        mods[i].sig.mtime_ns = get64(&c);
        mods[i].sig.ctime_ns = get64(&c);
        mods[i].sig.inode = get64(&c);
        mods[i].diag_start = get32(&c);
        mods[i].diag_count = get32(&c);
        uint32_t ni = get32(&c);
        if (!c.ok || ni > 1000000) return false;
        mods[i].imports = (char **)arena_alloc(db->arena, (ni ? ni : 1) * sizeof(char *));
        mods[i].dep_paths = (char **)arena_alloc(db->arena, (ni ? ni : 1) * sizeof(char *));
        mods[i].nimports = ni;
        for (uint32_t j = 0; j < ni; j++) {
            mods[i].imports[j] = get_str(&c, db->arena);
            mods[i].dep_paths[j] = get_str(&c, db->arena);
        }
    }
    uint32_t nd = get32(&c);
    if (!c.ok || nd > 1000000) return false;
    DiagEntry *diags = (DiagEntry *)arena_alloc(db->arena, (nd ? nd : 1) * sizeof(DiagEntry));
    for (uint32_t i = 0; i < nd; i++) {
        DiagEntry *de = &diags[i];
        memset(de, 0, sizeof *de);
        de->kind = (DiagKind)get8(&c);
        uint32_t line = get32(&c), col = get32(&c);
        char *file = get_str(&c, db->arena);
        char *msg = get_str(&c, db->arena);
        uint8_t hh = get8(&c);
        char *hint = hh ? get_str(&c, db->arena) : NULL;
        de->loc = loc_make(file, (int)line, (int)col);
        de->msg = msg;
        de->hint = hint;
    }
    if (!c.ok) return false;
    if (!tag || strcmp(tag, db->tag) != 0) return false;
    if (!rt || strcmp(rt, root ? root : "") != 0) return false;
    out->valid = true;
    out->complete = complete;
    out->root = rt;
    out->context_hash = ctx;
    out->mods = mods;
    out->nmods = nmods;
    out->diags = diags;
    out->ndiags = nd;
    return true;
}

/* ---- maintenance -------------------------------------------------- */

void cache_clear(CacheDB *db) {
    if (!db->dir) return;
#if defined(_WIN32)
    char *pat = path_join(db->arena, db->dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            char *p = path_join(db->arena, db->dir, fd.cFileName);
            DeleteFileA(p);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(db->dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char *p = path_join(db->arena, db->dir, de->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) unlink(p);
    }
    closedir(d);
#endif
}

void cache_report(CacheDB *db, FILE *out) {
    CacheStats *s = &db->stats;
    fprintf(out, "cache directory: %s\n", db->dir);
    fprintf(out, "cache: %llu lookups, %llu hits, %llu misses, %llu corrupt, %llu writes (%llu write errors)\n",
            (unsigned long long)s->lookups, (unsigned long long)s->hits,
            (unsigned long long)s->misses, (unsigned long long)s->corrupt,
            (unsigned long long)s->writes, (unsigned long long)s->write_errors);
    fprintf(out, "modules: %llu loaded, %llu parsed, %llu interface hits, %llu body hits, %llu body misses\n",
            (unsigned long long)s->modules, (unsigned long long)s->parsed,
            (unsigned long long)s->interface_hits, (unsigned long long)s->body_hits,
            (unsigned long long)s->body_misses);
    fprintf(out, "source bytes hashed: %llu\n", (unsigned long long)s->bytes_hashed);
}

uint64_t cache_hash_file(CacheDB *db, const char *path, size_t *out_size, bool *ok) {
    char *data = NULL;
    size_t n = 0;
    if (read_entire_file(db->arena, path, &data, &n) != 0) {
        if (ok) *ok = false;
        return 0;
    }
    if (out_size) *out_size = n;
    db->stats.bytes_hashed += n;
    if (ok) *ok = true;
    return zag_hash64(data, n);
}
