/* llvm_dyn.c - runtime resolution of the LLVM C API (see llvm_dyn.h). */
#include "llvm_dyn.h"

#if defined(ZAG_LLVM_DYNAMIC)

#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/ErrorHandling.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define ZAG_LLVM_DEF(name) __typeof__(&name) zag_llvm_##name;
ZAG_LLVM_FUNCS(ZAG_LLVM_DEF)
#undef ZAG_LLVM_DEF

#define ZAG_LLVM_NAME(name) #name,
static const char *const zag_llvm_names[] = { ZAG_LLVM_FUNCS(ZAG_LLVM_NAME) };
#undef ZAG_LLVM_NAME

#define ZAG_LLVM_SLOT(name) (void **)&zag_llvm_##name,
static void **const zag_llvm_slots[] = { ZAG_LLVM_FUNCS(ZAG_LLVM_SLOT) };
#undef ZAG_LLVM_SLOT

#define ZAG_LLVM_COUNT (sizeof zag_llvm_names / sizeof zag_llvm_names[0])

static int g_state = 0;          /* 0 = not tried, 1 = ready, -1 = failed */
static char g_error[1024];
static char g_path[1024];

static const char *const CANDIDATES[] = {
#ifdef ZAG_LLVM_LIBPATH
    ZAG_LLVM_LIBPATH,
#endif
#ifdef ZAG_LLVM_SONAME
    ZAG_LLVM_SONAME,
#endif
    "libLLVM.so",
    "libLLVM-25.so",
    "libLLVM-24.so",
    "libLLVM-23.so",
    "libLLVM-22.so",
    "libLLVM-21.so",
    "libLLVM-20.so",
    "libLLVM-19.so",
    "libLLVM-18.so",
    "libLLVM-17.so",
    "libLLVM-16.so",
    "libLLVM-15.so",
    "libLLVM.dylib",
    "libLLVM-21.dylib",
    "libLLVM-20.dylib",
    "libLLVM-19.dylib",
    "libLLVM-18.dylib",
    "LLVM-C.dll",
};

#if !defined(_WIN32)
#include <dirent.h>
#endif

#if defined(_WIN32)
typedef HMODULE zag_lib_t;
static zag_lib_t lib_open(const char *name) { return LoadLibraryA(name); }
static void *lib_sym(zag_lib_t h, const char *name) {
    return (void *)GetProcAddress(h, name);
}
static void lib_close(zag_lib_t h) { FreeLibrary(h); }
#else
typedef void *zag_lib_t;
static zag_lib_t lib_open(const char *name) { return dlopen(name, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(zag_lib_t h, const char *name) { return dlsym(h, name); }
static void lib_close(zag_lib_t h) { dlclose(h); }
#endif

#if !defined(_WIN32) && defined(ZAG_LLVM_LIBDIR)
/* Distribution packages ship only the versioned object (libLLVM-21.so.1),
 * without the libLLVM.so development symlink, and the version is not known at
 * compile time. Open the newest match in the configured libdir. */
static zag_lib_t lib_open_in_libdir(char *out, size_t outsz) {
    DIR *d = opendir(ZAG_LLVM_LIBDIR);
    if (!d) return NULL;
    char best[256] = {0};
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        if (strncmp(n, "libLLVM", 7) != 0) continue;
        if (strstr(n, "LLVM-C")) continue;   /* C API wrapper, not libLLVM */
        if (!strstr(n, ".so") && !strstr(n, ".dylib")) continue;
        if (strlen(n) >= sizeof best) continue;
        if (strcmp(n, best) > 0) snprintf(best, sizeof best, "%s", n);
    }
    closedir(d);
    if (!best[0]) return NULL;
    snprintf(out, outsz, "%s/%s", ZAG_LLVM_LIBDIR, best);
    return lib_open(out);
}
#endif

int zag_llvm_ensure(void) {
    if (g_state > 0) return 0;
    if (g_state < 0) return -1;

    const char *env = getenv("ZAG_LLVM_LIB");
    const char *env_list[2];
    size_t nenv = 0;
    if (env && env[0]) env_list[nenv++] = env;

    zag_lib_t lib = NULL;
    const char *tried[64];
    size_t ntried = 0;
    for (size_t i = 0; i < nenv && !lib; i++) {
        lib = lib_open(env_list[i]);
        if (!lib) tried[ntried++ < 63 ? ntried - 1 : 63] = env_list[i];
    }
    if (!lib) {
        for (size_t i = 0; i < sizeof CANDIDATES / sizeof CANDIDATES[0] && !lib; i++) {
            lib = lib_open(CANDIDATES[i]);
            if (lib) { snprintf(g_path, sizeof g_path, "%s", CANDIDATES[i]); break; }
            if (ntried < 63) tried[ntried++] = CANDIDATES[i];
        }
    }
#if !defined(_WIN32) && defined(ZAG_LLVM_LIBDIR)
    if (!lib) {
        char path[1200];
        lib = lib_open_in_libdir(path, sizeof path);
        if (lib) snprintf(g_path, sizeof g_path, "%s", path);
    }
#endif
    if (!lib) {
        StrBuf sb;
        Arena *tmp = arena_create();
        sb_init(&sb, tmp);
        sb_puts(&sb, "cannot load the LLVM shared library (tried:");
        for (size_t i = 0; i < ntried; i++) sb_printf(&sb, " %s", tried[i]);
        sb_puts(&sb, "). Install an LLVM runtime package, or set ZAG_LLVM_LIB "
                     "to its full path.");
        snprintf(g_error, sizeof g_error, "%s", sb_cstr(&sb));
        arena_destroy(tmp);
        g_state = -1;
        return -1;
    }

    for (size_t i = 0; i < ZAG_LLVM_COUNT; i++) {
        void *p = lib_sym(lib, zag_llvm_names[i]);
        if (!p) {
            snprintf(g_error, sizeof g_error,
                     "the LLVM library '%.512s' does not export %.128s; Zag "
                     "needs a matching LLVM (16-19) installation",
                     g_path[0] ? g_path : "?", zag_llvm_names[i]);
            lib_close(lib);
            g_state = -1;
            return -1;
        }
        *zag_llvm_slots[i] = p;
    }
    g_state = 1;
    return 0;
}

const char *zag_llvm_error(void) { return g_error; }
const char *zag_llvm_library_path(void) { return g_path[0] ? g_path : "libLLVM"; }

#else

/* Non-dynamic build: llvm_dyn.h provides inline stubs and the linker
 * resolves the real symbols. */
typedef int zag_llvm_dyn_translation_unit_is_not_empty;

#endif /* ZAG_LLVM_DYNAMIC */
