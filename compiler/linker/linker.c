/* linker.c - native linking driver.
 *
 * The final link uses the system C compiler driver (cc/clang/gcc) which links:
 *   the Zag object file + the Zag runtime C sources + libc/libm.
 * A C driver is required for native builds on every supported platform.
 */
#define _POSIX_C_SOURCE 200809L

#include "linker.h"

#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static char *l_exe_dir(Arena *arena) {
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

char **linker_find_runtime_sources(Arena *arena, size_t *count) {
    static const char *RUNTIME_CS[] = {
        "core/core.c", "memory/allocator.c", "strings/strings.c",
        "io/io.c", "math/math.c", "platform/platform.c",
    };
    const size_t NRT = sizeof RUNTIME_CS / sizeof RUNTIME_CS[0];

    PtrList files; ptrlist_init(&files, arena);

    const char *env = getenv("ZAG_RUNTIME_DIR");
    const char *dirs[16];
    size_t ndirs = 0;
    if (env && env[0]) dirs[ndirs++] = env;
    char *exed = l_exe_dir(arena);
    if (exed) {
        /* walk up several levels to find the dev tree, plus install layout */
        dirs[ndirs++] = path_join(arena, exed, "../runtime");
        dirs[ndirs++] = path_join(arena, exed, "../../runtime");
        dirs[ndirs++] = path_join(arena, exed, "../../../runtime");
        dirs[ndirs++] = path_join(arena, exed, "../lib/zag/runtime");
        dirs[ndirs++] = path_join(arena, exed, "../../lib/zag/runtime");
    }

    for (size_t d = 0; d < ndirs; d++) {
        bool complete = true;
        for (size_t i = 0; i < NRT; i++) {
            char *p = path_join(arena, dirs[d], RUNTIME_CS[i]);
            if (!file_exists(p)) { complete = false; break; }
        }
        if (!complete) continue;
        for (size_t i = 0; i < NRT; i++)
            ptrlist_push(&files, path_join(arena, dirs[d], RUNTIME_CS[i]));
        *count = files.count;
        return (char **)files.items;
    }
    *count = 0;
    return NULL;
}

/* check a command name is executable via PATH */
static bool file_executable(const char *path) {
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return true;
    const char *base = path_basename(path);
    if (!strchr(base, '.')) {
        static const char *exts[] = { ".exe", ".cmd", ".bat", ".com" };
        char cand[4096];
        for (size_t i = 0; i < sizeof exts / sizeof exts[0]; i++) {
            snprintf(cand, sizeof cand, "%s%s", path, exts[i]);
            attr = GetFileAttributesA(cand);
            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
                return true;
        }
    }
    return false;
#else
    return access(path, X_OK) == 0;
#endif
}

static bool access_via_path(const char *name) {
    if (strchr(name, '/')
#ifdef _WIN32
        || strchr(name, '\\')
#endif
    ) return file_executable(name);
    const char *path = getenv("PATH");
#ifdef _WIN32
    const char *path_sep = ";";
    if (!path || !path[0]) path = "";
#else
    const char *path_sep = ":";
    if (!path || !path[0]) path = "/usr/local/bin:/usr/bin:/bin";
#endif
    char *copy = strdup(path);
    if (!copy) return false;
    char *save = NULL;
    bool found = false;
    for (char *tok = strtok_r(copy, path_sep, &save); tok; tok = strtok_r(NULL, path_sep, &save)) {
        char full[4096];
        snprintf(full, sizeof full, "%s/%s", tok, name);
        if (file_executable(full)) { found = true; break; }
    }
    free(copy);
    return found;
}

static bool is_msvc_driver(const char *cc) {
    const char *base = path_basename(cc);
    return !strcmp(base, "cl") || !strcmp(base, "cl.exe");
}

/* ------------------------------------------------------------------ */
/* runtime object cache                                                 */
/* ------------------------------------------------------------------ */

/* Compiling the runtime C sources on every link dominated small builds
 * (about 180 of 217 ms for a hello-world program). The objects are emitted
 * once into a content-addressed directory and reused. The key covers the
 * runtime sources, the compiler driver, the target and the version, so a
 * changed source or toolchain never reuses a stale object. */

static char *rt_cache_root(Arena *a) {
    const char *env = getenv("ZAG_RT_CACHE_DIR");
    if (env && env[0]) return arena_strdup(a, env);
    env = getenv("ZAG_CACHE_DIR");
    if (env && env[0]) return path_join(a, env, "rt");
#ifdef _WIN32
    env = getenv("LOCALAPPDATA");
    if (env && env[0]) return path_join(a, env, "zag/rt");
    return NULL;
#else
    env = getenv("XDG_CACHE_HOME");
    if (env && env[0]) return path_join(a, env, "zag/rt");
    env = getenv("HOME");
    if (env && env[0]) return path_join(a, env, ".cache/zag/rt");
    return NULL;
#endif
}

static bool rt_cache_disabled(void) {
    const char *env = getenv("ZAG_NO_RT_CACHE");
    return env && env[0] && env[0] != '0';
}

static uint64_t rt_cache_key(char **rt, size_t nrt, const char *cc) {
    uint64_t h = zag_hash64("zag-rt", 6);
    h = zag_hash_mix(h, zag_hash64(ZAG_VERSION_STRING, strlen(ZAG_VERSION_STRING)));
    for (size_t i = 0; i < nrt; i++) {
        uint64_t fh = 0;
        size_t sz = 0;
        if (hash_file_fast(rt[i], &fh, &sz) != 0) return 0;
        const char *base = path_basename(rt[i]);
        h = zag_hash_mix(h, zag_hash64(base, strlen(base)));
        h = zag_hash_mix(h, fh);
    }
    h = zag_hash_mix(h, zag_hash64(cc, strlen(cc)));
    return h;
}

/* Removes a directory and the regular files directly inside it. */
static void remove_dir_contents(const char *dir) {
#ifdef _WIN32
    (void)dir;
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) unlink(path);
    }
    closedir(d);
    rmdir(dir);
#endif
}

/* Compiles the runtime sources into `dir`. Returns false on any failure. */
static bool rt_compile_objects(Arena *a, char **rt, size_t nrt, char **objs,
                               const char *cc) {
    bool msvc = is_msvc_driver(cc);
    PtrList argv;
    ptrlist_init(&argv, a);
    for (size_t i = 0; i < nrt; i++) {
        argv.count = 0;
        ptrlist_push(&argv, (void *)cc);
        ptrlist_push(&argv, (void *)(msvc ? "/nologo" : "-O2"));
        if (!msvc) ptrlist_push(&argv, (void *)"-std=c11");
        ptrlist_push(&argv, (void *)(msvc ? "/c" : "-c"));
        ptrlist_push(&argv, rt[i]);
        ptrlist_push(&argv, (void *)(msvc ? "/Fo:" : "-o"));
        ptrlist_push(&argv, objs[i]);
        ptrlist_push(&argv, NULL);
        int rc = run_program((char *const *)argv.items, NULL);
        if (rc != 0 || !file_exists(objs[i])) return false;
    }
    return true;
}

/* Returns the cached object paths for the runtime sources, or NULL when the
 * cache cannot be used (the caller then compiles the C sources directly). */
static char **rt_cached_objects(Arena *a, char **rt, size_t nrt, const char *cc,
                                bool is_native) {
    if (!is_native || rt_cache_disabled() || !cc) return NULL;
    char *root = rt_cache_root(a);
    if (!root) return NULL;
    uint64_t key = rt_cache_key(rt, nrt, cc);
    if (!key) return NULL;
    char *dir = arena_sprintf(a, "%s/%016llx", root, (unsigned long long)key);
    char *ready = arena_sprintf(a, "%s/ready", dir);

    char **objs = (char **)arena_alloc(a, nrt * sizeof(char *));
    for (size_t i = 0; i < nrt; i++)
        objs[i] = arena_sprintf(a, "%s/%zu.o", dir, i);
    if (file_exists(ready)) return objs;

    if (mkdir_p(root) != 0 && !dir_exists(root)) return NULL;

    char *tmp = arena_sprintf(a, "%s.tmp-%ld", dir, (long)getpid());
    remove_dir_contents(tmp);
    if (mkdir_p(tmp) != 0) return NULL;

    char **tmpobjs = (char **)arena_alloc(a, nrt * sizeof(char *));
    for (size_t i = 0; i < nrt; i++)
        tmpobjs[i] = arena_sprintf(a, "%s/%zu.o", tmp, i);
    if (!rt_compile_objects(a, rt, nrt, tmpobjs, cc)) {
        remove_dir_contents(tmp);
        return NULL;
    }
    if (write_entire_file(arena_sprintf(a, "%s/ready", tmp), "1", 1) != 0) {
        remove_dir_contents(tmp);
        return NULL;
    }
    if (rename(tmp, dir) != 0) {
        /* another process published the same key first */
        remove_dir_contents(tmp);
        if (!file_exists(ready)) return NULL;
    }
    for (size_t i = 0; i < nrt; i++)
        if (!file_exists(objs[i])) return NULL;
    return objs;
}

static const char *find_host_cc(void) {
    const char *envcc = getenv("ZAG_CC");
    if (envcc && envcc[0]) return envcc;
#ifdef _WIN32
    /* prefer clang: it ships with LLVM and can link with either the MSVC
     * or MinGW toolchain; fall back to cl from a VS developer prompt. */
    const char *candidates[] = { "clang", "cl", "gcc" };
#else
    const char *candidates[] = { "cc", "gcc", "clang" };
#endif
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++)
        if (access_via_path(candidates[i])) return candidates[i];
    return NULL;
}

int linker_link(Arena *arena, Diag *diag, const LinkOptions *opts) {
    size_t nrt = 0;
    char **rt = linker_find_runtime_sources(arena, &nrt);

    const char *cc = NULL;
    if (opts->linker_hint && opts->linker_hint[0]) {
        cc = opts->linker_hint;
    } else {
        cc = find_host_cc();
    }

    if (!cc) {
#ifdef _WIN32
        const char *tried = "clang, cl, gcc";
#else
        const char *tried = "cc, gcc, clang";
#endif
        diag_error(diag, loc_make(NULL, 0, 0),
                   "no C compiler driver found (looked for: %s).\n"
                   "  The final link step uses the system C toolchain.\n"
                   "  Install one, or set ZAG_CC to an explicit compiler path.", tried);
        return -1;
    }

    if (!opts->is_native && !strstr(cc, "clang")) {
        diag_error(diag, loc_make(NULL, 0, 0),
                   "cross-linking target '%s' requires a toolchain that can target it.\n"
                   "  Install clang and set ZAG_CC=clang, or install the target's\n"
                   "  sysroot and linker, then set ZAG_CC accordingly.", opts->triple);
        return -1;
    }

    /* Reuse prebuilt runtime objects when possible; otherwise pass the C
     * sources to the driver, which compiles and links them in one step. */
    char **rtobjs = rt_cached_objects(arena, rt, nrt, cc, opts->is_native);

    PtrList argv;
    ptrlist_init(&argv, arena);
    ptrlist_push(&argv, (void *)cc);
    bool msvc = is_msvc_driver(cc);
    if (msvc) {
        ptrlist_push(&argv, (void *)"/nologo");
        ptrlist_push(&argv, (void *)"/O2");
    } else {
        ptrlist_push(&argv, (void *)"-O2");
        ptrlist_push(&argv, (void *)"-std=c11");
        if (!opts->is_native) {
            ptrlist_push(&argv, (void *)"-target");
            ptrlist_push(&argv, (void *)opts->triple);
        }
    }
    ptrlist_push(&argv, (void *)opts->obj_path);
    for (size_t i = 0; i < nrt; i++)
        ptrlist_push(&argv, rtobjs ? (void *)rtobjs[i] : (void *)rt[i]);
    if (msvc) {
        char *fe = arena_sprintf(arena, "/Fe:%s", opts->out_exe);
        ptrlist_push(&argv, fe);
    } else {
        ptrlist_push(&argv, (void *)"-o");
        ptrlist_push(&argv, (void *)opts->out_exe);
#if !defined(__APPLE__) && !defined(_WIN32)
        ptrlist_push(&argv, (void *)"-lm");
#endif
    }
    ptrlist_push(&argv, NULL);

    int rc = run_program((char *const *)argv.items, NULL);
    if (rc == -1) {
        diag_error(diag, loc_make(NULL, 0, 0), "failed to invoke the linker '%s'", cc);
        return -1;
    }
    if (rc != 0) {
        StrBuf cmd; sb_init(&cmd, arena);
        for (size_t i = 0; argv.items[i]; i++)
            sb_printf(&cmd, "%s%s", i ? " " : "", (const char *)argv.items[i]);
        diag_error(diag, loc_make(NULL, 0, 0),
                   "linking failed (exit status %d)\n  command: %s", rc, sb_cstr(&cmd));
        return rc;
    }
    return 0;
}
