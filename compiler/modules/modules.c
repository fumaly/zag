/* modules.c - module discovery and loading. */
#define _POSIX_C_SOURCE 200809L
#include "modules.h"
#include "../lexer/lexer.h"
#include "../parser/parser.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

/* Find the directory of the current executable (best effort). */
static char *exe_dir(Arena *arena) {
    char buf[4096];
#if defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = '\0';
        char *slash = strrchr(buf, '/');
        if (slash) { *slash = '\0'; return arena_strdup(arena, buf); }
    }
#elif defined(__APPLE__)
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char *slash = strrchr(buf, '/');
        if (slash) { *slash = '\0'; return arena_strdup(arena, buf); }
    }
#elif defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof buf);
    if (n > 0 && n < sizeof buf) {
        char *slash = strrchr(buf, '/');
        char *bslash = strrchr(buf, '\\');
        char *last = (slash && bslash) ? (slash > bslash ? slash : bslash) : (slash ? slash : bslash);
        if (last) { *last = '\0'; return arena_strdup(arena, buf); }
    }
#endif
    return NULL;
}

/* A std tree is identified by core/core.zag, so an unrelated directory that
 * happens to be called `std` is never picked up. */
static bool is_std_tree(Arena *arena, const char *dir) {
    return file_exists(path_join(arena, path_join(arena, dir, "core"), "core.zag")) != 0;
}

/* Walks up from the root source file so an in-tree project finds <repo>/std
 * even when the compiler binary lives outside the source tree. */
static const char *find_std_upward(Arena *arena, const char *start_dir) {
    if (!start_dir || !start_dir[0]) return NULL;
    char *dir = arena_strdup(arena, start_dir);
    for (int depth = 0; depth < 16; depth++) {
        char *cand = path_join(arena, dir, "std");
        if (is_std_tree(arena, cand)) return cand;
        char *parent = path_dirname(arena, dir);
        if (!parent || !parent[0] || !strcmp(parent, dir) || !strcmp(parent, ".")) return NULL;
        dir = parent;
    }
    return NULL;
}

const char *mod_find_std_dir(Arena *arena) { return mod_find_std_dir_for(arena, NULL); }

const char *mod_find_std_dir_for(Arena *arena, const char *main_file) {
    const char *env = getenv("ZAG_STD_DIR");
    if (env && env[0] && dir_exists(env)) return env;

    char *exed = exe_dir(arena);
    if (!exed) return NULL;
    /* dev build tree: <exe_dir>/../std (or deeper); install: share/zag/std */
    const char *candidates[] = {
        "../std",
        "../../std",
        "../../../std",
        "../share/zag/std",
        "../lib/zag/std",
    };
    for (size_t i = 0; i < 5; i++) {
        char *p = path_join(arena, exed, candidates[i]);
        if (is_std_tree(arena, p)) return p;
    }
    if (main_file) return find_std_upward(arena, path_dirname(arena, main_file));
    return NULL;
}

ModuleLoader *mod_loader_create(Arena *arena, Diag *diag, const char *main_file) {
    ModuleLoader *ml = (ModuleLoader *)arena_calloc(arena, sizeof(ModuleLoader));
    ml->arena = arena;
    ml->diag = diag;
    strmap_init(&ml->loaded_map, arena);
    strmap_init(&ml->loading_map, arena);
    if (main_file) ml->main_dir = path_dirname(arena, main_file);
    ml->std_dir = (char *)mod_find_std_dir_for(arena, main_file);
    return ml;
}

static Module *find_loaded(ModuleLoader *ml, const char *name) {
    return (Module *)strmap_get_cstr(&ml->loaded_map, name);
}

static bool is_loading(ModuleLoader *ml, const char *name) {
    for (size_t i = 0; i < ml->nloading; i++)
        if (!strcmp(ml->loading[i], name)) return true;
    return false;
}

static Module *module_register(ModuleLoader *ml, const char *name, const char *path, Program *prog) {
    Module *m = (Module *)arena_calloc(ml->arena, sizeof(Module));
    m->name = name;
    m->path = path;
    m->prog = prog;
    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind == DECL_FN) {
            FnDecl *fd = d->u.fn;
            fd->qualname = arena_concat3(ml->arena, name, ".", fd->name);
            if (m->nfns == m->fns_cap) {
                size_t ncap = m->fns_cap ? m->fns_cap * 2 : 16;
                FnDecl **nf = (FnDecl **)arena_alloc(ml->arena, ncap * sizeof(FnDecl *));
                if (m->nfns) memcpy(nf, m->fns, m->nfns * sizeof(FnDecl *));
                m->fns = nf;
                m->fns_cap = ncap;
            }
            m->fns[m->nfns++] = fd;
        } else if (d->kind == DECL_STRUCT) {
            StructDecl *sd = d->u.st;
            sd->qualname = arena_concat3(ml->arena, name, ".", sd->name);
            if (m->nstructs == m->structs_cap) {
                size_t ncap = m->structs_cap ? m->structs_cap * 2 : 16;
                StructDecl **ns = (StructDecl **)arena_alloc(ml->arena, ncap * sizeof(StructDecl *));
                if (m->nstructs) memcpy(ns, m->structs, m->nstructs * sizeof(StructDecl *));
                m->structs = ns;
                m->structs_cap = ncap;
            }
            m->structs[m->nstructs++] = sd;
        }
    }
    if (ml->nloaded == ml->loaded_cap) {
        size_t ncap = ml->loaded_cap ? ml->loaded_cap * 2 : 16;
        Module **nl = (Module **)arena_alloc(ml->arena, ncap * sizeof(Module *));
        if (ml->nloaded) memcpy(nl, ml->loaded, ml->nloaded * sizeof(Module *));
        ml->loaded = nl;
        ml->loaded_cap = ncap;
    }
    ml->loaded[ml->nloaded++] = m;
    strmap_put(&ml->loaded_map, m->name, strlen(m->name), m);
    return m;
}

Module *mod_import(ModuleLoader *ml, const char *name, Loc loc) {
    if (!name || !name[0]) return NULL;

    Module *mloaded = find_loaded(ml, name);
    if (mloaded) {
        if (!mloaded->done) {
            /* import of a module that is still loading: a dependency cycle.
             * Zag tolerates cycles for mutual recursion (all declarations are
             * registered before bodies are analyzed), so report a warning. */
            diag_warn(ml->diag, loc, "circular import of module '%s'", name);
            diag_hint(ml->diag, "supported for mutual recursion; declarations must not depend on each other's definitions");
        }
        return mloaded;
    }

    if (is_loading(ml, name)) {
        diag_error(ml->diag, loc, "circular import of module '%s'", name);
        char chain[256];
        chain[0] = '\0';
        size_t off = 0;
        for (size_t i = 0; i < ml->nloading && off < sizeof chain - 1; i++) {
            int n = snprintf(chain + off, sizeof chain - off, "%s -> ", ml->loading[i]);
            if (n < 0) break;
            off += (size_t)n;
        }
        if (off < sizeof chain - 1) snprintf(chain + off, sizeof chain - off, "%s", name);
        diag_note(ml->diag, loc, "import chain: %s", chain);
        return NULL;
    }

    /* candidate paths */
    char *path = NULL;
    if (ml->std_dir) {
        char *dir = path_join(ml->arena, ml->std_dir, name);
        char *file = arena_sprintf(ml->arena, "%s/%s.zag", dir, name);
        if (file_exists(file)) path = file;
    }
    if (!path && ml->main_dir) {
        char *file = arena_sprintf(ml->arena, "%s/%s.zag", ml->main_dir, name);
        if (file_exists(file)) path = file;
    }

    if (!path) {
        StrBuf sb; sb_init(&sb, ml->arena);
        sb_puts(&sb, "module '");
        sb_puts(&sb, name);
        sb_puts(&sb, "' not found.\n  searched: ");
        if (ml->std_dir) sb_printf(&sb, "%s/%s/%s.zag, ", ml->std_dir, name, name);
        if (ml->main_dir) sb_printf(&sb, "%s/%s.zag", ml->main_dir, name);
        diag_error(ml->diag, loc, "%s", sb_cstr(&sb));
        diag_hint(ml->diag, "make sure the module file exists or the standard library directory is configured (ZAG_STD_DIR)");
        return NULL;
    }

    /* push on import stack */
    if (ml->nloading == ml->loading_cap) {
        size_t ncap = ml->loading_cap ? ml->loading_cap * 2 : 16;
        const char **nl = (const char **)arena_alloc(ml->arena, ncap * sizeof(const char *));
        if (ml->nloading) memcpy(nl, ml->loading, ml->nloading * sizeof(const char *));
        ml->loading = nl;
        ml->loading_cap = ncap;
    }
    ml->loading[ml->nloading++] = name;

    /* parse the module file */
    char *data = NULL;
    size_t dlen = 0;
    if (read_entire_file(ml->arena, path, &data, &dlen) != 0) {
        diag_error(ml->diag, loc, "cannot read module file '%s'", path);
        ml->nloading--;
        return NULL;
    }
    TokList *toks = lex_source(ml->arena, path, data, dlen, ml->diag);
    Program *prog = parse_tokens(ml->arena, toks, path, name, ml->diag);

    /* register the module, then recursively resolve ITS imports (relative
     * to this module's directory); the loading stack detects cycles */
    Module *m = module_register(ml, name, path, prog);

    const char *saved_dir = ml->main_dir;
    ml->main_dir = path_dirname(ml->arena, path);

    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind == DECL_IMPORT)
            mod_import(ml, d->u.im->module, d->u.im->loc);
    }

    ml->main_dir = saved_dir;
    ml->nloading--;
    m->done = true;
    return m;
}
