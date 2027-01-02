/* incremental.c - cache-aware incremental checking.
 *
 * Pipeline:
 *   1. load the import graph; for each module either restore its interface
 *      from the cache (validated by content hash, dependency interface hashes,
 *      a recomputed interface hash, and a checksum) or parse it;
 *   2. type-check only the modules whose body result is not cached;
 *   3. replay cached diagnostics for the modules that were skipped;
 *   4. write back entries for every module whose interface is valid.
 *
 * Any inconsistency (a cycle while restoring, a parse error, a corrupt or
 * inconsistent entry, a changed interface) falls back to the classic full
 * pipeline for that run. The fallback is slower but never accepts stale data.
 */
#if defined(__APPLE__)
/* Darwin extensions such as sysctlbyname are hidden by strict
 * _POSIX_C_SOURCE unless the full C namespace is requested. */
#define _DARWIN_C_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
#include "incremental.h"

#include "../lexer/lexer.h"
#include "../parser/parser.h"
#include "../semantic/semantic.h"
#include "../modules/modules.h"
#include "../types/types.h"

#if defined(_WIN32)
#include <windows.h>
static double now_ms(void) { return (double)GetTickCount64(); }
static int auto_jobs(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys < 3ull * 1024 * 1024 * 1024) n = 1;
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    return n;
}
#else
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
static int auto_jobs(void) {
#if defined(__APPLE__)
    int n = 0;
    size_t len = sizeof n;
    if (sysctlbyname("hw.ncpu", &n, &len, NULL, 0) != 0) n = 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            unsigned long long kb = 0;
            if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) {
                if (kb < 3ull * 1024 * 1024) n = 1;
                break;
            }
        }
        fclose(f);
    }
#endif
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    return (int)n;
}
#endif

#ifndef ZAG_VERSION_STRING
#define ZAG_VERSION_STRING "0.0.3"
#endif

typedef struct IncMod {
    const char *name;       /* NULL for the root file */
    const char *path;
    bool is_root;
    bool loading;
    bool interface_ok;
    bool parsed;            /* source was parsed in this run */
    bool body_valid;        /* body result available (cached or checked) */
    bool body_checked;      /* body checked in this run */
    bool body_ok;           /* no errors in the body diagnostics */
    bool body_capped;
    uint64_t content_hash;
    FileSig sig;
    uint64_t iface_hash;
    uint64_t iface_bytes_hash;
    const char *iface_bytes;  /* canonical interface bytes (arena or entry) */
    size_t iface_len;
    CacheEntry *entry;
    Module *mod;
    Program *prog;          /* AST when parsed in this run */
    Arena *body_arena;      /* statements/expressions; released after checking */
    char **imports;
    size_t nimports;
    uint64_t *import_hashes;
    struct IncMod **deps;
    DiagEntry *pre_diags;
    size_t npre;
    DiagEntry *body_diags;
    size_t nbody;
    const char *reason;
} IncMod;

typedef struct Inc {
    Arena *arena;
    Diag *diag;
    Sem *sem;
    CacheDB *cache;
    StrMap by_name;
    IncMod **mods;
    size_t nmods;
    size_t mods_cap;
    bool failed;
    bool timing;            /* a caller asked for stats or timings */
    bool low_memory;        /* two-phase parse: headers first, bodies on demand */
    const char *fail_reason;
    CheckOutcome *out;
    const char *root_dir;
    const char *std_dir;
    uint64_t tag_hash;
    uint64_t context_hash;
    StrMap known_hashes;    /* path -> uint64_t* (verified content hash) */
    StrMap force_parse;     /* path -> marker */
} Inc;

const char *incremental_cache_tag(Arena *arena, bool ownership) {
    return arena_sprintf(arena, "zag-%s;fmt-%d;own-%d", ZAG_VERSION_STRING,
                         ZAG_CACHE_FORMAT, ownership ? 1 : 0);
}

static void inc_add(Inc *in, IncMod *m) {
    if (in->nmods == in->mods_cap) {
        size_t ncap = in->mods_cap ? in->mods_cap * 2 : 32;
        IncMod **nm = (IncMod **)arena_alloc(in->arena, ncap * sizeof(IncMod *));
        if (in->nmods) memcpy(nm, in->mods, in->nmods * sizeof(IncMod *));
        in->mods = nm;
        in->mods_cap = ncap;
    }
    in->mods[in->nmods++] = m;
}

static void merge_stats(CheckOutcome *out, CacheDB *db) {
    CacheStats cs = db->stats;
    cs.modules = out->stats.modules;
    cs.parsed = out->stats.parsed;
    cs.bytes_hashed = out->stats.bytes_hashed;
    cs.interface_hits = out->stats.interface_hits;
    cs.body_hits = out->stats.body_hits;
    cs.body_misses = out->stats.body_misses;
    cs.invalidated_self = out->stats.invalidated_self;
    cs.invalidated_deps = out->stats.invalidated_deps;
    out->stats = cs;
}

static void inc_fail(Inc *in, const char *why) {
    if (!in->failed) {
        in->failed = true;
        in->fail_reason = why;
    }
}

/* ------------------------------------------------------------------ */
/* source reading and parsing                                           */
/* ------------------------------------------------------------------ */

static bool read_source(Inc *in, Arena *a, const char *path, char **src,
                        size_t *len, uint64_t *hash, FileSig *sig) {
    double t0 = now_ms();
    if (read_entire_file_hashed(a, path, src, len, hash, sig) != 0) return false;
    if (hash) {
        in->out->stats.bytes_hashed += *len;
        in->out->hash_ms += now_ms() - t0;
    }
    return true;
}

static bool strict_hash_env(void) {
    const char *v = getenv("ZAG_STRICT_HASH");
    return v && v[0] == '1' && v[1] == '\0';
}

/* Source text and tokens are both dead once a module is parsed: the parser
 * interns every name it keeps into the declaration arena. One rewound arena
 * per module therefore replaces a per-module malloc and, more importantly,
 * stops the source text of every module from staying resident for the whole
 * run. */
static Arena *g_scratch;

static Arena *inc_scratch_arena(void) {
    if (!g_scratch) g_scratch = arena_create();
    else arena_rewind(g_scratch, 4u << 20);
    return g_scratch;
}

static void inc_scratch_free(void) {
    if (g_scratch) arena_destroy(g_scratch);
    g_scratch = NULL;
}

static Program *parse_source(Inc *in, Arena *ta, Arena *decl_arena,
                             const char *path, const char *modname,
                             const char *src, size_t len, bool headers_only,
                             Arena **out_body) {
    double t0 = in->timing ? now_ms() : 0.0;
    TokList *toks = lex_source(ta, path, src, len, in->diag);
    double t1 = in->timing ? now_ms() : 0.0;
    Arena *body = NULL;
    Program *prog;
    if (headers_only) {
        prog = parse_tokens_headers(decl_arena, toks, path, modname, in->diag);
    } else {
        body = arena_create();
        prog = parse_tokens_into(decl_arena, body, toks, path, modname, in->diag);
    }
    if (in->timing) {
        in->out->lex_ms += t1 - t0;
        in->out->parse_ms += now_ms() - t1;
    }
    if (out_body) *out_body = body;
    else if (body) arena_destroy(body);
    return prog;
}

/* Drops function bodies from a header-only program so that a later pass cannot
 * read freed memory. */
static void clear_bodies(Program *prog) {
    if (!prog) return;
    for (size_t i = 0; i < prog->ndecls; i++)
        if (prog->decls[i]->kind == DECL_FN) prog->decls[i]->u.fn->body = NULL;
}

/* Second phase of the two-phase parse: re-lexes one module and parses only its
 * function bodies into `body_arena`, leaving the declarations untouched. */
static bool parse_bodies_from_disk(Inc *in, IncMod *m, Program *prog,
                                  Arena *body_arena) {
    Arena *ta = inc_scratch_arena();
    char *src = NULL;
    size_t len = 0;
    FileSig sig;
    if (!read_source(in, ta, m->path, &src, &len, NULL, &sig)) return false;
    /* The source was read and hashed earlier in this same run; a metadata
     * match is the same evidence the manifest fast path accepts, so the
     * second full-content hash is only needed when the metadata moved (or
     * when ZAG_STRICT_HASH=1 asks for it). */
    if (strict_hash_env() || !file_sig_eq(&sig, &m->sig)) {
        uint64_t hash = zag_hash64(src, len);
        if (hash != m->content_hash) return false;
    }
    TokList *toks = lex_source(ta, m->path, src, len, in->diag);
    if (diag_has_errors(in->diag)) return false;
    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind != DECL_FN) continue;
        if (!d->u.fn->body_tok) continue;
        parse_fn_body(in->arena, body_arena, toks, d->u.fn, m->path,
                      m->is_root ? NULL : m->name, in->diag);
    }
    return !diag_has_errors(in->diag);
}

/* Statement and expression nodes are the bulk of a parsed module. Once the
 * module's body has been checked, nothing reads them again: the comment and
 * type tables, diagnostics and the serialized interface all live in the
 * declaration arena. Dropping the body arena after each module keeps the
 * cold-check peak at roughly one module's AST instead of the whole project's. */
static void drop_program_bodies(Program *prog, Arena *body) {
    if (!body) return;
    if (prog) {
        for (size_t i = 0; i < prog->ndecls; i++) {
            Decl *d = prog->decls[i];
            if (d->kind == DECL_FN) d->u.fn->body = NULL;
        }
    }
    arena_destroy(body);
}

/* ------------------------------------------------------------------ */
/* module construction                                                  */
/* ------------------------------------------------------------------ */

static void mod_push_fn(Arena *a, Module *m, FnDecl *fd) {
    if (m->nfns == m->fns_cap) {
        size_t ncap = m->fns_cap ? m->fns_cap * 2 : 16;
        FnDecl **nf = (FnDecl **)arena_alloc(a, ncap * sizeof(FnDecl *));
        if (m->nfns) memcpy(nf, m->fns, m->nfns * sizeof(FnDecl *));
        m->fns = nf;
        m->fns_cap = ncap;
    }
    m->fns[m->nfns++] = fd;
}

static void mod_push_struct(Arena *a, Module *m, StructDecl *sd) {
    if (m->nstructs == m->structs_cap) {
        size_t ncap = m->structs_cap ? m->structs_cap * 2 : 16;
        StructDecl **ns = (StructDecl **)arena_alloc(a, ncap * sizeof(StructDecl *));
        if (m->nstructs) memcpy(ns, m->structs, m->nstructs * sizeof(StructDecl *));
        m->structs = ns;
        m->structs_cap = ncap;
    }
    m->structs[m->nstructs++] = sd;
}

/* Builds a Module from a parsed Program. For modules the qualified names are
 * "<module>.<name>"; for the root file they stay unqualified. */
static Module *make_module(Inc *in, Program *prog, const char *name,
                           const char *path, bool is_root) {
    Arena *a = in->arena;
    Module *m = (Module *)arena_calloc(a, sizeof(Module));
    m->name = name;
    m->path = path;
    m->is_root = is_root;
    m->prog = prog;
    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind == DECL_FN) {
            FnDecl *fd = d->u.fn;
            fd->qualname = is_root ? fd->name : arena_concat3(a, name, ".", fd->name);
            mod_push_fn(a, m, fd);
        } else if (d->kind == DECL_STRUCT) {
            StructDecl *sd = d->u.st;
            sd->qualname = is_root ? sd->name : arena_concat3(a, name, ".", sd->name);
            mod_push_struct(a, m, sd);
        }
    }
    size_t nimp = 0;
    for (size_t i = 0; i < prog->ndecls; i++)
        if (prog->decls[i]->kind == DECL_IMPORT) nimp++;
    m->imports = (char **)arena_alloc(a, (nimp ? nimp : 1) * sizeof(char *));
    m->import_hashes = (uint64_t *)arena_alloc(a, (nimp ? nimp : 1) * sizeof(uint64_t));
    for (size_t i = 0; i < prog->ndecls; i++) {
        if (prog->decls[i]->kind == DECL_IMPORT)
            m->imports[m->nimports++] = (char *)prog->decls[i]->u.im->module;
    }
    return m;
}

static void annotate_program(Inc *in, Program *prog, const char *name, bool is_root) {
    Arena *a = prog->arena ? prog->arena : in->arena;
    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind == DECL_FN) {
            FnDecl *fd = d->u.fn;
            if (!fd->qualname)
                fd->qualname = is_root ? fd->name : arena_concat3(a, name, ".", fd->name);
        } else if (d->kind == DECL_STRUCT) {
            StructDecl *sd = d->u.st;
            if (!sd->qualname)
                sd->qualname = is_root ? sd->name : arena_concat3(a, name, ".", sd->name);
        }
    }
}

/* ------------------------------------------------------------------ */
/* path resolution (same rules as modules.c)                            */
/* ------------------------------------------------------------------ */

static char *resolve_import(Inc *in, const char *name, const char *from_dir,
                            Loc loc) {
    if (in->std_dir) {
        char *dir = path_join(in->arena, in->std_dir, name);
        char *file = arena_concat4(in->arena, dir, "/", name, ".zag");
        if (file_exists(file)) return file;
    }
    if (from_dir) {
        char *file = arena_concat4(in->arena, from_dir, "/", name, ".zag");
        if (file_exists(file)) return file;
    }
    diag_error(in->diag, loc, "module '%s' not found", name);
    diag_hint(in->diag, "searched the standard library and '%s'",
              from_dir ? from_dir : ".");
    return NULL;
}

/* ------------------------------------------------------------------ */
/* manifest verification                                                */
/* ------------------------------------------------------------------ */

typedef struct MvWorker {
    Inc *in;
    const Manifest *man;
    char **dirs;
    uint64_t *hashes;
    unsigned char *changed;
    size_t n;
    int tid;
    int nt;
    uint64_t bytes;
    bool strict;              /* ZAG_STRICT_HASH=1: ignore metadata */
} MvWorker;

static bool import_path_matches(Inc *in, const char *name, const char *from_dir,
                                const char *want) {
    char buf[4096];
    if (in->std_dir) {
        snprintf(buf, sizeof buf, "%s/%s/%s.zag", in->std_dir, name, name);
        if (file_exists(buf)) return strcmp(buf, want) == 0;
    }
    if (from_dir) {
        snprintf(buf, sizeof buf, "%s/%s.zag", from_dir, name);
        if (file_exists(buf)) return strcmp(buf, want) == 0;
    }
    return false;
}

static void mv_run(MvWorker *w) {
    for (size_t i = (size_t)w->tid; i < w->n; i += (size_t)w->nt) {
        const ManifestMod *mm = &w->man->mods[i];
        FileSig sig;
        bool have_sig = file_signature(mm->path, &sig);
        bool matched = false;
        /* Metadata match is the warm no-op fast path: a compiler run should
         * not have to read every source file to discover that nothing
         * changed. ZAG_STRICT_HASH=1 forces full content verification. */
        if (!w->strict && have_sig && file_sig_eq(&sig, &mm->sig)) {
            w->hashes[i] = mm->content_hash;
            matched = true;
        } else {
            uint64_t h = 0;
            size_t sz = 0;
            if (hash_file_fast(mm->path, &h, &sz) != 0) {
                w->changed[i] = 1;
                continue;
            }
            w->hashes[i] = h;
            w->bytes += sz;
            if (h != mm->content_hash) {
                w->changed[i] = 1;
                continue;
            }
            matched = true;
        }
        if (!matched) continue;
        /* A new file can shadow an import even when every source is byte
         * identical, so resolve every recorded import on a warm check. The
         * manifest maps only existing modules; each probe is a stat, not a
         * source read. */
        for (size_t j = 0; j < mm->nimports; j++) {
            if (!import_path_matches(w->in, mm->imports[j], w->dirs[i],
                                     mm->dep_paths[j])) {
                w->changed[i] = 1;
                break;
            }
        }
    }
}

#if defined(_WIN32)
static DWORD WINAPI mv_thread(LPVOID arg) {
    mv_run((MvWorker *)arg);
    hash_file_fast_release();
    return 0;
}
#else
static void *mv_thread(void *arg) {
    mv_run((MvWorker *)arg);
    hash_file_fast_release();
    return NULL;
}
#endif

typedef struct MvResult { bool all_match; uint64_t bytes; } MvResult;

/* Checks every source file listed in the manifest and re-resolves every
 * import. Files whose signature or hash matched are recorded as known hashes
 * so the incremental loader can skip reading them again. */
static MvResult manifest_verify(Inc *in, const Manifest *man, int jobs) {
    MvResult r;
    r.all_match = true;
    r.bytes = 0;
    if (man->nmods == 0) return r;
    size_t n = man->nmods;
    uint64_t *hashes = (uint64_t *)arena_alloc(in->arena, n * sizeof(uint64_t));
    unsigned char *changed = (unsigned char *)arena_calloc(in->arena, n);
    char **dirs = (char **)arena_alloc(in->arena, n * sizeof(char *));
    for (size_t i = 0; i < n; i++)
        dirs[i] = path_dirname(in->arena, man->mods[i].path);

    int nt = jobs > 0 ? jobs : auto_jobs();
    if (nt > (int)n) nt = (int)n;
    if (nt < 1) nt = 1;
    if (nt > 16) nt = 16;

    const char *strict_env = getenv("ZAG_STRICT_HASH");
    bool strict = strict_env && strict_env[0] == '1' && strict_env[1] == '\0';

    MvWorker *ws = (MvWorker *)arena_alloc(in->arena, (size_t)nt * sizeof(MvWorker));
    for (int t = 0; t < nt; t++) {
        ws[t].in = in;
        ws[t].man = man;
        ws[t].dirs = dirs;
        ws[t].hashes = hashes;
        ws[t].changed = changed;
        ws[t].n = n;
        ws[t].tid = t;
        ws[t].nt = nt;
        ws[t].bytes = 0;
        ws[t].strict = strict;
    }
#if defined(_WIN32)
    HANDLE *th = (HANDLE *)arena_alloc(in->arena, (size_t)nt * sizeof(HANDLE));
    for (int t = 1; t < nt; t++) th[t] = CreateThread(NULL, 0, mv_thread, &ws[t], 0, NULL);
    mv_run(&ws[0]);
    for (int t = 1; t < nt; t++) { WaitForSingleObject(th[t], INFINITE); CloseHandle(th[t]); }
#else
    pthread_t *th = (pthread_t *)arena_alloc(in->arena, (size_t)nt * sizeof(pthread_t));
    unsigned char *ok = (unsigned char *)arena_calloc(in->arena, (size_t)nt);
    for (int t = 1; t < nt; t++) {
        if (pthread_create(&th[t], NULL, mv_thread, &ws[t]) == 0) ok[t] = 1;
        else { ws[t].nt = 1; ws[t].tid = 0; mv_run(&ws[t]); }
    }
    mv_run(&ws[0]);
    for (int t = 1; t < nt; t++) if (ok[t]) pthread_join(th[t], NULL);
#endif
    for (int t = 0; t < nt; t++) r.bytes += ws[t].bytes;

    for (size_t i = 0; i < n; i++) {
        if (changed[i]) {
            r.all_match = false;
            strmap_put(&in->force_parse, man->mods[i].path, strlen(man->mods[i].path), (void *)1);
        } else {
            strmap_put(&in->known_hashes, man->mods[i].path, strlen(man->mods[i].path), &hashes[i]);
        }
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* loader                                                               */
/* ------------------------------------------------------------------ */

static IncMod *inc_load(Inc *in, const char *name, const char *path, bool is_root);

/* Slow self-check: re-encode a decoded interface and compare hashes. The
 * default path trusts the stored hash over the entry bytes, which the entry
 * checksum already covers. Set ZAG_CACHE_VERIFY=1 to also prove that the
 * encoder and decoder agree; the test suite runs with it enabled. */
static bool cache_round_trip_ok(Inc *in, Module *m, uint64_t expected) {
    const char *env = getenv("ZAG_CACHE_VERIFY");
    if (!env || env[0] != '1') return true;
    uint64_t re = 0;
    cache_interface_hashes(in->arena, m, &re, NULL);
    return re == expected;
}

static IncMod *inc_load_import(Inc *in, const char *name, const char *from_dir,
                               Loc loc) {
    IncMod *m = (IncMod *)strmap_get_cstr(&in->by_name, name);
    if (m) {
        if (m->loading || !m->interface_ok) {
            inc_fail(in, "circular import while restoring interfaces");
        }
        return m;
    }
    char *path = resolve_import(in, name, from_dir, loc);
    if (!path) {
        inc_fail(in, "unresolved import");
        return NULL;
    }
    return inc_load(in, name, path, false);
}

static void fill_import_hashes(IncMod *m) {
    for (size_t i = 0; i < m->nimports; i++) {
        IncMod *d = m->deps[i];
        m->import_hashes[i] = d ? d->iface_hash : 0;
    }
}

static IncMod *inc_load(Inc *in, const char *name, const char *path, bool is_root) {
    IncMod *m = (IncMod *)arena_calloc(in->arena, sizeof(IncMod));
    m->name = name;
    m->path = path;
    m->is_root = is_root;
    m->loading = true;
    inc_add(in, m);
    if (name) strmap_put(&in->by_name, name, strlen(name), m);

    /* The module's source text and tokens live here and are released when the
     * next module starts; nothing outside this module points into them. */
    Arena *ta = inc_scratch_arena();
    char *src = NULL;
    size_t len = 0;
    uint64_t hash = 0;
    uint64_t *known = (uint64_t *)strmap_get_cstr(&in->known_hashes, path);
    bool forced = strmap_get_cstr(&in->force_parse, path) != NULL;
    if (known && !forced && file_signature(path, &m->sig)) {
        /* The hash was verified from the manifest; refresh the signature so
         * the next manifest keeps the warm-path shortcut for this module. */
        hash = *known;
    } else if (!read_source(in, ta, path, &src, &len, &hash, &m->sig)) {
        diag_error_file(in->diag, path, 0, 0, "cannot read source file '%s'", path);
        inc_fail(in, "unreadable source");
        m->loading = false;
        return m;
    }
    m->content_hash = hash;

    CacheEntry *e = cache_lookup(in->cache, path, hash);
    if (e) {
        m->entry = e;
        m->imports = e->imports;
        m->nimports = e->nimports;
        m->import_hashes = (uint64_t *)arena_alloc(in->arena, (m->nimports ? m->nimports : 1) * sizeof(uint64_t));
        m->deps = (IncMod **)arena_alloc(in->arena, (m->nimports ? m->nimports : 1) * sizeof(IncMod *));
        const char *from_dir = path_dirname(in->arena, path);
        bool ok = true;
        for (size_t i = 0; i < m->nimports; i++) {
            Loc l = loc_make(path, 0, 0);
            m->deps[i] = inc_load_import(in, e->imports[i], from_dir, l);
            if (!m->deps[i]) ok = false;
        }
        if (ok && !in->failed) {
            Module *mod = (Module *)arena_calloc(in->arena, sizeof(Module));
            mod->name = name;
            mod->path = path;
            mod->is_root = is_root;
            mod->imports = m->imports;
            mod->nimports = m->nimports;
            mod->import_hashes = m->import_hashes;
            fill_import_hashes(m);
            if (cache_materialize(in->cache, e, mod, in->sem)) {
                /* The entry stores the hash of its canonical interface
                 * bytes; re-encoding the decoded declarations would repeat
                 * the full interface walk for every dependency. Verify the
                 * stored byte range instead. */
                uint64_t ibh = zag_hash64(e->raw + e->iface_off, e->iface_len);
                uint64_t ih = cache_merkle_hash(in->arena, mod, ibh);
                if (ibh == e->iface_bytes_hash && cache_round_trip_ok(in, mod, ibh)) {
                    if (is_root) sem_register_root(in->sem, mod);
                    else sem_register_module(in->sem, mod);
                    m->mod = mod;
                    m->iface_hash = ih;
                    m->iface_bytes_hash = ibh;
                    m->iface_bytes = (const char *)e->raw + e->iface_off;
                    m->iface_len = e->iface_len;
                    m->interface_ok = true;
                    m->pre_diags = e->diags;
                    m->npre = e->ndiags;
                    m->body_ok = e->body_ok;
                    m->body_capped = e->body_capped;
                    in->out->stats.interface_hits++;
                    m->reason = "interface cached";
                    m->loading = false;
                    return m;
                }
                in->out->stats.corrupt++;
                m->reason = "cached interface hash mismatch; reparsed";
            } else {
                in->out->stats.corrupt++;
                m->reason = "cached interface unreadable; reparsed";
            }
            /* the materialized declarations were not registered: safe to parse */
        } else {
            m->reason = "dependency interface changed; reparsed";
        }
    } else {
        m->reason = "source changed or no cache entry";
    }

    /* ---- parse the module ---- */
    if (!src) {
        uint64_t nh = 0;
        if (!read_source(in, ta, path, &src, &len, &nh, &m->sig)) {
            diag_error_file(in->diag, path, 0, 0, "cannot read source file '%s'", path);
            inc_fail(in, "unreadable source");
            m->loading = false;
            return m;
        }
        if (nh != m->content_hash) {
            /* the file changed after manifest verification: use the new hash */
            m->content_hash = nh;
            e = NULL;
            m->entry = NULL;
        }
    }
    size_t pre_start = in->diag->count;
    Program *prog = parse_source(in, ta, in->arena, path, is_root ? NULL : name,
                                 src, len, in->low_memory, &m->body_arena);
    if (diag_has_errors(in->diag)) {
        inc_fail(in, "parse error");
        m->loading = false;
        return m;
    }
    m->parsed = true;
    m->prog = prog;
    in->out->stats.parsed++;
    double t_mod = in->timing ? now_ms() : 0.0;
    Module *mod = make_module(in, prog, name, path, is_root);
    if (in->timing) in->out->module_ms += now_ms() - t_mod;
    m->mod = mod;
    m->imports = mod->imports;
    m->nimports = mod->nimports;
    m->import_hashes = mod->import_hashes;
    m->deps = (IncMod **)arena_alloc(in->arena, (m->nimports ? m->nimports : 1) * sizeof(IncMod *));

    /* interface-phase warnings from this file only */
    m->pre_diags = diag_snapshot_since(in->diag, pre_start, &m->npre);

    if (in->low_memory) {
        /* Headers only: no statement or expression nodes exist yet, so the
         * whole project's declarations fit in memory at once. The bodies are
         * parsed one module at a time during body checking. */
        m->body_arena = NULL;
    }

    if (is_root) {
        const char *from_dir = path_dirname(in->arena, path);
        for (size_t i = 0; i < m->nimports; i++) {
            Decl *d = NULL;
            for (size_t j = 0; j < prog->ndecls; j++)
                if (prog->decls[j]->kind == DECL_IMPORT &&
                    prog->decls[j]->u.im->module == m->imports[i]) { d = prog->decls[j]; break; }
            m->deps[i] = inc_load_import(in, m->imports[i], from_dir,
                                         d ? d->u.im->loc : loc_make(path, 0, 0));
            if (!m->deps[i]) { m->loading = false; return m; }
        }
        if (in->failed) { m->loading = false; return m; }
        fill_import_hashes(m);
        sem_register_root(in->sem, mod);
        sem_resolve_module(in->sem, mod);
    } else {
        sem_register_module(in->sem, mod);
        const char *from_dir = path_dirname(in->arena, path);
        for (size_t i = 0; i < m->nimports; i++) {
            Decl *d = NULL;
            for (size_t j = 0; j < prog->ndecls; j++)
                if (prog->decls[j]->kind == DECL_IMPORT &&
                    prog->decls[j]->u.im->module == m->imports[i]) { d = prog->decls[j]; break; }
            m->deps[i] = inc_load_import(in, m->imports[i], from_dir,
                                         d ? d->u.im->loc : loc_make(path, 0, 0));
            if (!m->deps[i]) { m->loading = false; return m; }
        }
        if (in->failed) { m->loading = false; return m; }
        fill_import_hashes(m);
        sem_resolve_module(in->sem, mod);
    }

    double t_hash = in->timing ? now_ms() : 0.0;
    StrBuf ifb;
    m->iface_bytes_hash = cache_encode_interface(in->arena, mod, &ifb);
    m->iface_bytes = ifb.data ? ifb.data : "";
    m->iface_len = ifb.len;
    m->iface_hash = cache_merkle_hash(in->arena, mod, m->iface_bytes_hash);
    if (in->timing) in->out->module_ms += now_ms() - t_hash;
    m->interface_ok = true;
    m->body_valid = false;
    in->out->stats.body_misses++;
    if (!m->reason) m->reason = "parsed";
    m->loading = false;
    return m;
}

/* ------------------------------------------------------------------ */
/* local edit fast path                                                 */
/* ------------------------------------------------------------------ */

static bool has_unresolved(Diag *d, size_t start) {
    for (size_t i = start; i < d->count; i++) {
        const char *m = d->items[i].msg;
        if (m && strstr(m, "unknown ")) return true;
    }
    return false;
}

static int cmp_cstr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool same_imports(Arena *a, IncMod *m, const ManifestMod *mm) {
    if (m->nimports != mm->nimports) return false;
    if (m->nimports == 0) return true;
    const char **x = (const char **)arena_alloc(a, m->nimports * sizeof(char *));
    const char **y = (const char **)arena_alloc(a, mm->nimports * sizeof(char *));
    for (size_t i = 0; i < m->nimports; i++) x[i] = m->imports[i];
    for (size_t i = 0; i < mm->nimports; i++) y[i] = mm->imports[i];
    qsort(x, m->nimports, sizeof(char *), cmp_cstr);
    qsort(y, mm->nimports, sizeof(char *), cmp_cstr);
    for (size_t i = 0; i < m->nimports; i++)
        if (strcmp(x[i], y[i]) != 0) return false;
    return true;
}

/* If only implementations changed (no interface and no import list), the
 * affected module's body is the only thing that needs rechecking. This path
 * loads just the transitive closure needed to check it, and falls back to the
 * full loader on anything it cannot prove local. */
static bool try_local_edit(Inc *base, Diag *diag, const char *root_file,
                           const Manifest *man, const MvResult *mv,
                           const CheckOptions *opts, CheckOutcome *out,
                           double t_start) {
    if (!opts->use_cache || !man->valid || !man->complete || mv->all_match)
        return false;

    Arena *a = base->arena;
    double t_load0 = now_ms();
    size_t nchanged = 0;
    for (size_t i = 0; i < man->nmods; i++) {
        const char *p = man->mods[i].path;
        if (strmap_get_cstr(&base->force_parse, p)) {
            if (man->mods[i].iface_bytes_hash == 0) return false;
            if ((size_t)man->mods[i].diag_start + man->mods[i].diag_count > man->ndiags)
                return false;
            nchanged++;
        }
    }
    if (nchanged == 0) return false;

    CheckOutcome lout = *out;
    Inc lin;
    memset(&lin, 0, sizeof lin);
    lin.arena = a;
    lin.diag = diag;
    lin.cache = base->cache;
    lin.out = &lout;
    lin.std_dir = base->std_dir;
    lin.tag_hash = base->tag_hash;
    lin.known_hashes = base->known_hashes;
    lin.force_parse = base->force_parse;
    lin.low_memory = base->low_memory;
    strmap_init(&lin.by_name, a);
    lin.sem = sem_new(a, diag, NULL, NULL);
    lin.sem->ownership = opts->ownership;

    StrMap changed;
    strmap_init(&changed, a);
    StrMap man_by_path;
    strmap_init(&man_by_path, a);
    for (size_t i = 0; i < man->nmods; i++)
        strmap_put(&man_by_path, man->mods[i].path, strlen(man->mods[i].path),
                   (void *)&man->mods[i]);
    bool root_loaded = false;
    for (size_t i = 0; i < man->nmods; i++) {
        const ManifestMod *mm = &man->mods[i];
        if (!strmap_get_cstr(&base->force_parse, mm->path)) continue;
        bool is_root = strcmp(mm->path, root_file) == 0;
        const char *name = (mm->name && mm->name[0]) ? mm->name : NULL;
        if (is_root) {
            if (root_loaded) continue;
            root_loaded = true;
        } else if (name && strmap_get_cstr(&lin.by_name, name)) {
            continue;
        }
        strmap_put(&changed, mm->path, strlen(mm->path), (void *)1);
        inc_load(&lin, name, mm->path, is_root);
        if (lin.failed) return false;
    }
    if (diag_has_errors(diag)) return false;
    double t_load1 = now_ms();

    StrMap lmods;
    strmap_init(&lmods, a);
    for (size_t i = 0; i < lin.nmods; i++)
        strmap_put(&lmods, lin.mods[i]->path, strlen(lin.mods[i]->path), lin.mods[i]);

    /* every loaded module must either be one of the changed ones or come
     * from an unchanged, verified cache entry */
    for (size_t i = 0; i < lin.nmods; i++) {
        IncMod *m = lin.mods[i];
        if (strmap_get_cstr(&changed, m->path)) continue;
        if (!m->interface_ok || m->parsed) return false;
        const ManifestMod *mm = (const ManifestMod *)strmap_get_cstr(&man_by_path, m->path);
        if (!mm || mm->iface_bytes_hash != m->iface_bytes_hash) return false;
    }

    for (size_t i = 0; i < man->nmods; i++) {
        const ManifestMod *mm = &man->mods[i];
        if (strmap_get_cstr(&changed, mm->path)) continue;
        for (uint32_t k = 0; k < mm->diag_count; k++) {
            DiagEntry *de = &man->diags[mm->diag_start + k];
            diag_record(diag, de->kind, de->loc, de->msg, de->hint);
        }
    }

    size_t bstart = diag->count;
    for (size_t i = 0; i < man->nmods; i++) {
        const ManifestMod *mm = &man->mods[i];
        if (!strmap_get_cstr(&changed, mm->path)) continue;
        IncMod *m = (IncMod *)strmap_get_cstr(&lmods, mm->path);
        if (!m || !m->parsed || !m->prog) return false;
        if (m->iface_bytes_hash != mm->iface_bytes_hash) return false;
        if (!same_imports(a, m, mm)) return false;
        Arena *temp_body = NULL;
        if (lin.low_memory) {
            temp_body = arena_create();
            if (!parse_bodies_from_disk(&lin, m, m->prog, temp_body)) {
                clear_bodies(m->prog);
                arena_destroy(temp_body);
                return false;
            }
        }
        size_t s2 = diag->count;
        int e0 = diag->errors;
        sem_check_program_bodies(lin.sem, m->prog);
        m->body_diags = diag_snapshot_since(diag, s2, &m->nbody);
        m->body_ok = (diag->errors == e0);
        m->body_capped = diag->errors_capped;
        m->body_valid = !m->body_capped;
        m->body_checked = true;
        if (temp_body) {
            clear_bodies(m->prog);
            arena_destroy(temp_body);
        } else {
            drop_program_bodies(m->prog, m->body_arena);
            m->body_arena = NULL;
        }
    }
    if (has_unresolved(diag, bstart)) return false;
    double t_body1 = now_ms();

    /* rebuild the manifest: unchanged modules keep their diagnostics, changed
     * modules get their new hashes and diagnostics */
    size_t total = 0;
    for (size_t i = 0; i < man->nmods; i++) {
        const ManifestMod *mm = &man->mods[i];
        IncMod *m = (IncMod *)strmap_get_cstr(&lmods, mm->path);
        if (strmap_get_cstr(&changed, mm->path) && m) total += m->npre + m->nbody;
        else total += mm->diag_count;
    }
    ManifestMod *nmm = (ManifestMod *)arena_alloc(a, man->nmods * sizeof(ManifestMod));
    DiagEntry *nd = (DiagEntry *)arena_alloc(a, (total ? total : 1) * sizeof(DiagEntry));
    size_t dc = 0;
    for (size_t i = 0; i < man->nmods; i++) {
        const ManifestMod *mm = &man->mods[i];
        nmm[i] = *mm;
        IncMod *m = (IncMod *)strmap_get_cstr(&lmods, mm->path);
        if (strmap_get_cstr(&changed, mm->path) && m) {
            nmm[i].content_hash = m->content_hash;
            nmm[i].sig = m->sig;
            nmm[i].iface_bytes_hash = m->iface_bytes_hash;
            nmm[i].diag_start = (uint32_t)dc;
            if (m->npre) { memcpy(nd + dc, m->pre_diags, m->npre * sizeof(DiagEntry)); dc += m->npre; }
            if (m->nbody) { memcpy(nd + dc, m->body_diags, m->nbody * sizeof(DiagEntry)); dc += m->nbody; }
            nmm[i].diag_count = (uint32_t)(dc - nmm[i].diag_start);
        } else {
            nmm[i].diag_start = (uint32_t)dc;
            if (mm->diag_count)
                memcpy(nd + dc, man->diags + mm->diag_start, mm->diag_count * sizeof(DiagEntry));
            dc += mm->diag_count;
            nmm[i].diag_count = mm->diag_count;
        }
    }
    bool complete = !diag->errors_capped;
    cache_manifest_write(lin.cache, root_file, complete, man->context_hash,
                         nmm, man->nmods, nd, dc);

    for (size_t i = 0; i < man->nmods; i++) {
        const ManifestMod *mm = &man->mods[i];
        if (!strmap_get_cstr(&changed, mm->path)) continue;
        IncMod *m = (IncMod *)strmap_get_cstr(&lmods, mm->path);
        if (!m || !m->mod) continue;
        m->mod->content_hash = m->content_hash;
        m->mod->iface_hash = m->iface_hash;
        size_t nd2 = m->npre + m->nbody;
        DiagEntry *all = (DiagEntry *)arena_alloc(a, (nd2 ? nd2 : 1) * sizeof(DiagEntry));
        if (m->npre) memcpy(all, m->pre_diags, m->npre * sizeof(DiagEntry));
        if (m->nbody) memcpy(all + m->npre, m->body_diags, m->nbody * sizeof(DiagEntry));
        cache_write(lin.cache, m->mod, m->body_valid, m->body_ok, m->body_capped,
                    all, nd2, man->context_hash, m->iface_bytes, m->iface_len,
                    m->iface_bytes_hash);
    }

    lout.used_incremental = true;
    lout.stats.local_hits = 1;
    lout.stats.modules = man->nmods;
    lout.stats.body_hits = man->nmods - nchanged;
    lout.stats.body_misses = nchanged;
    lout.stats.invalidated_self = nchanged;
    merge_stats(&lout, lin.cache);
    lout.load_ms = t_load1 - t_load0;
    lout.body_ms = t_body1 - t_load1;
    lout.write_ms = now_ms() - t_body1;
    lout.rc = diag_has_errors(diag) ? 1 : 0;
    lout.total_ms = now_ms() - t_start;
    *out = lout;
    if (opts->why)
        printf("  local edit: %zu changed file(s), %zu module interface(s) loaded\n",
               nchanged, lin.nmods);
    return true;
}

/* ------------------------------------------------------------------ */
/* global interface context                                             */
/* ------------------------------------------------------------------ */

typedef struct { const char *path; uint64_t hash; } CtxItem;

static int cmp_ctx(const void *a, const void *b) {
    const CtxItem *x = (const CtxItem *)a;
    const CtxItem *y = (const CtxItem *)b;
    return strcmp(x->path, y->path);
}

/* Zag resolves names through one global namespace, so a body result depends on
 * every interface loaded in the program (not only on direct imports). This
 * hash makes body caches conservative but correct. */
static uint64_t compute_context_hash(Inc *in) {
    CtxItem *items = (CtxItem *)arena_alloc(in->arena,
                                            (in->nmods ? in->nmods : 1) * sizeof(CtxItem));
    size_t n = 0;
    for (size_t i = 0; i < in->nmods; i++) {
        IncMod *m = in->mods[i];
        if (!m->interface_ok) continue;
        items[n].path = m->path;
        items[n].hash = m->iface_hash;
        n++;
    }
    qsort(items, n, sizeof(CtxItem), cmp_ctx);
    uint64_t h = zag_hash64("zag-context", 11);
    h = zag_hash_mix(h, n);
    for (size_t i = 0; i < n; i++) {
        h = zag_hash_mix(h, zag_hash64(items[i].path, strlen(items[i].path)));
        h = zag_hash_mix(h, items[i].hash);
    }
    return h;
}

/* ------------------------------------------------------------------ */
/* fallback                                                             */
/* ------------------------------------------------------------------ */

static int run_classic(Arena *arena, Diag *diag, const char *root_file) {
    diag_reset(diag);
    char *src = NULL;
    size_t len = 0;
    if (read_entire_file(arena, root_file, &src, &len) != 0) {
        diag_error_file(diag, root_file, 0, 0, "cannot read source file '%s'", root_file);
        return 1;
    }
    Arena *ta = arena_create();
    TokList *toks = lex_source(ta, root_file, src, len, diag);
    Program *prog = parse_tokens(arena, toks, root_file, NULL, diag);
    arena_destroy(ta);
    if (diag_has_errors(diag)) return 1;
    ModuleLoader *mods = mod_loader_create(arena, diag, root_file);
    sem_analyze(arena, prog, mods, diag);
    return diag_has_errors(diag) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* driver                                                               */
/* ------------------------------------------------------------------ */

static int incremental_check_inner(Arena *arena, Diag *diag,
                                   const char *root_file,
                                   const CheckOptions *opts, CheckOutcome *out,
                                   CacheDB **out_cache) {
    memset(out, 0, sizeof *out);
    double t_start = now_ms();
    types_init(arena);

    Inc in;
    memset(&in, 0, sizeof in);
    in.arena = arena;
    in.diag = diag;
    in.out = out;
    strmap_init(&in.by_name, arena);
    in.root_dir = path_dirname(arena, root_file);
    in.std_dir = mod_find_std_dir_for(arena, root_file);
    strmap_init(&in.known_hashes, arena);
    strmap_init(&in.force_parse, arena);

    in.timing = opts->stats || opts->timings;
    in.low_memory = opts->low_memory && !opts->fast_memory;
    const char *tag = incremental_cache_tag(arena, opts->ownership);
    in.tag_hash = zag_hash64(tag, strlen(tag));
    in.cache = cache_open(arena, root_file, opts->use_cache, opts->cache_dir, tag);
    *out_cache = in.cache;
    out->cache_dir = in.cache->dir;
    if (opts->clear_cache) cache_clear(in.cache);

    if (!opts->use_cache) {
        out->fallback = true;
        out->used_incremental = false;
        double t0 = now_ms();
        out->rc = run_classic(arena, diag, root_file);
        out->fallback_ms = now_ms() - t0;
        out->total_ms = now_ms() - t_start;
        out->stats.modules = in.nmods;
        merge_stats(out, in.cache);
        goto out_rc;
    }

    /* ---- whole-program manifest: exact no-op fast path ---- */
    Manifest man;
    MvResult mv = {false, 0};
    if (!opts->clear_cache && cache_manifest_load(in.cache, root_file, &man)) {
        double t_verify = now_ms();
        mv = manifest_verify(&in, &man, opts->jobs);
        out->hash_ms += now_ms() - t_verify;
        out->stats.bytes_hashed += mv.bytes;
        if (mv.all_match && man.complete) {
            for (size_t i = 0; i < man.ndiags; i++) {
                DiagEntry *de = &man.diags[i];
                diag_record(diag, de->kind, de->loc, de->msg, de->hint);
            }
            out->used_incremental = true;
            out->stats.manifest_hits = 1;
            out->stats.modules = man.nmods;
            out->rc = diag_has_errors(diag) ? 1 : 0;
            out->total_ms = now_ms() - t_start;
            if (opts->why)
                printf("  manifest: %zu files unchanged, replayed cached result\n", man.nmods);
            goto out_rc;
        }
        if (try_local_edit(&in, diag, root_file, &man, &mv, opts, out, t_start))
            goto out_rc;
        diag_reset(diag);
    }

    in.sem = sem_new(arena, diag, NULL, NULL);
    in.sem->ownership = opts->ownership;

    double t_load = now_ms();
    IncMod *root = inc_load(&in, NULL, root_file, true);
    out->load_ms = now_ms() - t_load;

    if (in.failed || !root || !root->interface_ok) {
        out->fallback = true;
        out->used_incremental = false;
        double t0 = now_ms();
        out->rc = run_classic(arena, diag, root_file);
        out->fallback_ms = now_ms() - t0;
        out->total_ms = now_ms() - t_start;
        out->stats.modules = in.nmods;
        merge_stats(out, in.cache);
        goto out_rc;
    }

    in.context_hash = compute_context_hash(&in);
    for (size_t i = 0; i < in.nmods; i++) {
        IncMod *m = in.mods[i];
        if (!m->entry || !m->interface_ok) continue;
        m->body_valid = m->entry->body_valid &&
            m->entry->body_fingerprint == cache_body_fingerprint(
                m->content_hash, m->iface_hash, in.tag_hash, in.context_hash);
        if (m->body_valid) {
            in.out->stats.body_hits++;
            m->reason = "interface cached, body cached";
        } else {
            in.out->stats.body_misses++;
            if (strmap_get_cstr(&in.force_parse, m->path)) in.out->stats.invalidated_self++;
            else in.out->stats.invalidated_deps++;
            m->reason = "interface cached, body needs checking";
        }
    }

    Program *root_prog = root->prog;
    if (!root_prog) root_prog = program_new(arena, root_file, NULL);
    in.sem->prog = root_prog;

    /* interface-level errors cannot be cached safely: run the full pipeline */
    sem_validate_entry(in.sem);
    if (diag_has_errors(diag)) {
        out->fallback = true;
        out->used_incremental = false;
        double t0 = now_ms();
        out->rc = run_classic(arena, diag, root_file);
        out->fallback_ms = now_ms() - t0;
        out->total_ms = now_ms() - t_start;
        out->stats.modules = in.nmods;
        merge_stats(out, in.cache);
        goto out_rc;
    }

    /* ---- body checking, dependency-first ---- */
    double t_body = now_ms();
    for (size_t i = in.nmods; i-- > 0;) {
        IncMod *m = in.mods[i];
        if (!m->interface_ok) continue;
        if (m->body_valid) {
            for (size_t k = 0; k < m->npre; k++) {
                DiagEntry *de = &m->pre_diags[k];
                diag_record(diag, de->kind, de->loc, de->msg, de->hint);
            }
            if (m->body_capped) diag->errors_capped = 1;
            continue;
        }
        size_t start = diag->count;
        int errs0 = diag->errors;
        bool cap0 = diag->errors_capped;
        Program *prog = m->prog;
        Arena *temp_decl = NULL;
        Arena *temp_body = NULL;
        if (prog && in.low_memory) {
            temp_body = arena_create();
            if (!parse_bodies_from_disk(&in, m, prog, temp_body)) {
                clear_bodies(prog);
                arena_destroy(temp_body);
                inc_fail(&in, "body reparse failed while checking");
                break;
            }
        }
        if (!prog) {
            /* interface came from the cache; parse the body on demand */
            char *src = NULL;
            size_t len = 0;
            uint64_t hash = 0;
            Arena *ta = inc_scratch_arena();
            if (!read_source(&in, ta, m->path, &src, &len, &hash, &m->sig) ||
                hash != m->content_hash) {
                inc_fail(&in, "source changed while checking");
                break;
            }
            Arena *decl_arena = in.arena;
            if (in.low_memory) temp_decl = decl_arena = arena_create();
            prog = parse_source(&in, ta, decl_arena, m->path,
                                m->is_root ? NULL : m->name, src, len, false,
                                &m->body_arena);
            if (diag_has_errors(diag)) {
                if (temp_decl) { drop_program_bodies(prog, m->body_arena); arena_destroy(temp_decl); m->body_arena = NULL; }
                inc_fail(&in, "parse error while checking body");
                break;
            }
            annotate_program(&in, prog, m->name, m->is_root);
            sem_resolve_ast(in.sem, prog);
            if (diag_has_errors(diag)) {
                if (temp_decl) { drop_program_bodies(prog, m->body_arena); arena_destroy(temp_decl); m->body_arena = NULL; }
                inc_fail(&in, "type resolution failed while checking body");
                break;
            }
            m->prog = prog;
        }
        sem_check_program_bodies(in.sem, prog);
        m->body_checked = true;
        m->body_diags = diag_snapshot_since(diag, start, &m->nbody);
        m->body_ok = (diag->errors == errs0);
        m->body_capped = cap0 || diag->errors_capped;
        /* A capped diagnostic stream cannot be replayed faithfully. */
        m->body_valid = !m->body_capped;
        if (temp_body) {
            clear_bodies(prog);
            arena_destroy(temp_body);
        } else {
            drop_program_bodies(m->prog, m->body_arena);
            m->body_arena = NULL;
        }
        if (temp_decl) arena_destroy(temp_decl);
    }
    out->body_ms = now_ms() - t_body;

    if (in.failed) {
        out->fallback = true;
        out->used_incremental = false;
        double t0 = now_ms();
        out->rc = run_classic(arena, diag, root_file);
        out->fallback_ms = now_ms() - t0;
        out->total_ms = now_ms() - t_start;
        out->stats.modules = in.nmods;
        merge_stats(out, in.cache);
        goto out_rc;
    }

    /* ---- write cache entries ---- */
    double t_write = now_ms();
    for (size_t i = 0; i < in.nmods; i++) {
        IncMod *m = in.mods[i];
        if (!m->interface_ok || !m->mod) continue;
        m->mod->content_hash = m->content_hash;
        m->mod->iface_hash = m->iface_hash;
        if (m->body_valid && !m->body_checked) continue;   /* unchanged entry */
        size_t nd = 0;
        DiagEntry *all = NULL;
        if (m->npre || m->nbody) {
            all = (DiagEntry *)arena_alloc(arena, (m->npre + m->nbody) * sizeof(DiagEntry));
            if (m->npre) memcpy(all, m->pre_diags, m->npre * sizeof(DiagEntry));
            if (m->nbody) memcpy(all + m->npre, m->body_diags, m->nbody * sizeof(DiagEntry));
            nd = m->npre + m->nbody;
        }
        cache_write(in.cache, m->mod, m->body_valid, m->body_ok, m->body_capped, all, nd,
                    in.context_hash, m->iface_bytes, m->iface_len, m->iface_bytes_hash);
    }
    /* ---- whole-program manifest ---- */
    bool complete = !diag->errors_capped;
    size_t nm = 0;
    size_t total_diags = 0;
    for (size_t i = 0; i < in.nmods; i++)
        total_diags += in.mods[i]->npre + in.mods[i]->nbody;
    ManifestMod *mm = (ManifestMod *)arena_alloc(arena, (in.nmods ? in.nmods : 1) * sizeof(ManifestMod));
    DiagEntry *md = (DiagEntry *)arena_alloc(arena, (total_diags ? total_diags : 1) * sizeof(DiagEntry));
    size_t dcount = 0;
    for (size_t i = 0; i < in.nmods; i++) {
        IncMod *m = in.mods[i];
        if (!m->interface_ok || !m->mod) { complete = false; continue; }
        mm[nm].name = m->name ? m->name : "";
        mm[nm].path = m->path;
        mm[nm].content_hash = m->content_hash;
        mm[nm].sig = m->sig;
        mm[nm].iface_bytes_hash = m->iface_bytes_hash;
        mm[nm].diag_start = (uint32_t)dcount;
        if (m->npre) { memcpy(md + dcount, m->pre_diags, m->npre * sizeof(DiagEntry)); dcount += m->npre; }
        if (m->nbody) { memcpy(md + dcount, m->body_diags, m->nbody * sizeof(DiagEntry)); dcount += m->nbody; }
        mm[nm].diag_count = (uint32_t)(dcount - mm[nm].diag_start);
        mm[nm].imports = (char **)m->mod->imports;
        mm[nm].nimports = m->nimports;
        mm[nm].dep_paths = (char **)arena_alloc(arena, (m->nimports ? m->nimports : 1) * sizeof(char *));
        for (size_t j = 0; j < m->nimports; j++)
            mm[nm].dep_paths[j] = m->deps[j] ? (char *)m->deps[j]->path : (char *)"";
        if (!m->body_valid) complete = false;
        nm++;
    }
    if (in.cache->enabled)
        cache_manifest_write(in.cache, root_file, complete, in.context_hash,
                             mm, nm, md, dcount);
    out->write_ms = now_ms() - t_write;

    out->used_incremental = true;
    out->stats.modules = in.nmods;
    merge_stats(out, in.cache);
    out->rc = diag_has_errors(diag) ? 1 : 0;
    out->total_ms = now_ms() - t_start;

    if (opts->why) {
        for (size_t i = 0; i < in.nmods; i++) {
            IncMod *m = in.mods[i];
            printf("  %s: %s\n", m->path, m->reason ? m->reason : "?");
        }
    }

out_rc:
    return out->rc;
}

int incremental_check(Arena *arena, Diag *diag, const char *root_file,
                      const CheckOptions *opts, CheckOutcome *out) {
    CacheDB *cache = NULL;
    int rc = incremental_check_inner(arena, diag, root_file, opts, out, &cache);
    inc_scratch_free();
    cache_finish(cache);
    return rc;
}
