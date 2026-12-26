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
#include <windows.h>
#else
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

    StrBuf cmd; sb_init(&cmd, arena);
    if (is_msvc_driver(cc)) {
        sb_printf(&cmd, "%s /nologo /O2 /std:c11", cc);
        sb_printf(&cmd, " \"%s\"", opts->obj_path);
        for (size_t i = 0; i < nrt; i++)
            sb_printf(&cmd, " \"%s\"", rt[i]);
        sb_printf(&cmd, " /Fe:\"%s\"", opts->out_exe);
    } else {
        sb_printf(&cmd, "%s -O2 -std=c11 ", cc);
        if (!opts->is_native)
            sb_printf(&cmd, "-target %s ", opts->triple);
        sb_printf(&cmd, "\"%s\"", opts->obj_path);
        for (size_t i = 0; i < nrt; i++)
            sb_printf(&cmd, " \"%s\"", rt[i]);
        sb_printf(&cmd, " -o \"%s\"", opts->out_exe);
#if !defined(__APPLE__) && !defined(_WIN32)
        sb_printf(&cmd, " -lm");
#endif
    }

    char *cmdline = arena_strdup(arena, sb_cstr(&cmd));
    cmd_native(cmdline);
    int rc = system(cmdline);
    if (rc == -1) {
        diag_error(diag, loc_make(NULL, 0, 0), "failed to invoke the linker: %s", sb_cstr(&cmd));
        return -1;
    }
    if (rc != 0) {
        diag_error(diag, loc_make(NULL, 0, 0),
                   "linking failed (exit status %d)\n  command: %s", rc, sb_cstr(&cmd));
        return rc;
    }
    return 0;
}
