/* cli.c - Zag command-line interface and compilation driver.
 *
 * Commands:
 *   zag version
 *   zag help
 *   zag init <project>
 *   zag check <file.zag>
 *   zag build [flags] <file.zag>
 *   zag run <file.zag>
 *   zag emit-ir <file.zag>
 *   zag emit-zir <file.zag>
 *   zag test [directory]
 *   zag fmt [--check] <file.zag>
 *
 * Exit codes: 0 success, 1 compilation/test failure, 2 usage error.
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L

#include "cli.h"
#include "diagnostics/diag.h"
#include "ast/ast_print.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "semantic/semantic.h"
#include "incremental/incremental.h"
#include "cache/cache.h"
#include "zir/zir.h"
#include "llvm/backend.h"
#include "optimizer/optimizer.h"
#include "linker/linker.h"
#include "ast/ast.h"

#include <llvm-c/Core.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

#include "llvm/llvm_dyn.h"

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef ZAG_VERSION_STRING
#define ZAG_VERSION_STRING "0.0.3"
#endif

#define EXIT_OK     0
#define EXIT_FAIL   1
#define EXIT_USAGE  2

/* ------------------------------------------------------------------ */
/* helpers                                                              */
/* ------------------------------------------------------------------ */

static void print_help(FILE *out) {
    fputs(
    "Zag - a compiled, statically typed systems language (v" ZAG_VERSION_STRING ")\n"
    "\n"
    "USAGE:\n"
    "  zag <command> [options] <file>\n"
    "\n"
    "COMMANDS:\n"
    "  version                     print the compiler version and LLVM info\n"
    "  help                        print this message\n"
    "  init <name>                 create a new project directory\n"
    "  check <file.zag>            incremental type-check without code generation\n"
    "  build [flags] <file.zag>     compile to a native executable\n"
    "  run <file.zag>               compile and execute\n"
    "  emit-ir <file.zag>           print the generated LLVM IR to stdout\n"
    "  emit-zir <file.zag>          print the ZIR (experimental debug format)\n"
    "  test [directory]             compile and run integration tests\n"
    "  fmt [--check] <file.zag>     format the source file in place\n"
    "\n"
    "BUILD FLAGS:\n"
    "  -O0 | -O1 | -O2 | -O3        LLVM optimization level (default -O0)\n"
    "  --release                    alias for -O2\n"
    "  --target <t>                 target: x86_64-linux, aarch64-linux,\n"
    "                               x86_64-windows, aarch64-windows,\n"
    "                               x86_64-macos, aarch64-macos\n"
    "  -o <name>                    executable name\n"
    "  --out-dir <dir>              output directory (default: temp dir)\n"
    "  --emit-llvm                  also write the .ll file\n"
    "  --emit-obj                   keep the object file\n"
    "\n"
    "CHECK FLAGS:\n"
    "  --no-cache                   disable incremental cache reads and writes\n"
    "  --clear-cache                empty the cache before checking\n"
    "  --stats                      print cache and module statistics\n"
    "  --timings                    print phase timings\n"
    "  --why                        explain each module's cache decision\n"
    "  --jobs N                     hashing worker count (0 = automatic)\n"
    "  --low-memory                 two-phase parse (headers, then bodies on\n"
    "                               demand); the default, and the lowest peak RSS\n"
    "  --fast-memory                single-pass parse: keeps every body in memory\n"
    "                               (higher peak RSS, no second lex pass)\n"
    "  --cache-dir <dir>            override the cache directory\n"
    "  --no-ownership               disable ownership/borrow checking\n"
    "\n"
    "ENVIRONMENT:\n"
    "  ZAG_CC             C compiler driver used for linking (default: cc)\n"
    "  ZAG_RUNTIME_DIR    directory with the Zag runtime C sources\n"
    "  ZAG_STD_DIR        standard library directory\n"
    , out);
}

static int is_zag_file(const char *path) {
    if (!str_has_suffix(path, ".zag")) {
        fprintf(stderr, "zag: '%s' is not a .zag source file\n", path);
        return 0;
    }
    if (!file_exists(path)) {
        fprintf(stderr, "zag: file not found: '%s'\n", path);
        return 0;
    }
    return 1;
}

/* target mapping */
typedef struct { const char *spec; const char *triple; } TargetMap;
static const TargetMap TARGETS[] = {
    {"x86_64-linux",   "x86_64-unknown-linux-gnu"},
    {"aarch64-linux",  "aarch64-unknown-linux-gnu"},
    {"x86_64-windows", "x86_64-pc-windows-msvc"},
    {"aarch64-windows","aarch64-pc-windows-msvc"},
    {"x86_64-macos",   "x86_64-apple-macosx"},
    {"aarch64-macos",  "aarch64-apple-macosx"},
};

static char *resolve_triple(Arena *arena, const char *spec, bool *is_native) {
    /* native default */
    char *def = LLVMGetDefaultTargetTriple();
    char *defn = LLVMNormalizeTargetTriple(def);
    if (!spec) {
        char *r = arena_strdup(arena, defn);
        *is_native = true;
        LLVMDisposeMessage(def);
        LLVMDisposeMessage(defn);
        return r;
    }
    char *specn = LLVMNormalizeTargetTriple(spec);
    if (specn) {
        if (!strcmp(specn, defn)) {
            char *r = arena_strdup(arena, specn);
            *is_native = true;
            LLVMDisposeMessage(def);
            LLVMDisposeMessage(defn);
            LLVMDisposeMessage(specn);
            return r;
        }
        LLVMDisposeMessage(specn);
    }
    LLVMDisposeMessage(def);
    LLVMDisposeMessage(defn);

    for (size_t i = 0; i < sizeof TARGETS / sizeof TARGETS[0]; i++) {
        if (!strcmp(TARGETS[i].spec, spec)) {
            *is_native = false;
            return arena_strdup(arena, TARGETS[i].triple);
        }
    }
    /* assume the user passed a full LLVM triple */
    *is_native = false;
    return arena_strdup(arena, spec);
}

/* ------------------------------------------------------------------ */
/* compilation driver                                                   */
/* ------------------------------------------------------------------ */

typedef struct BuildRequest {
    const char *file;
    int opt_level;
    const char *target_spec;   /* NULL = native */
    const char *out_dir;       /* NULL = private temp dir */
    const char *exe_name;      /* NULL = source stem */
    bool emit_llvm;
    bool emit_zir;
    bool keep_obj;
    bool link;
    bool run;
    bool print_ir_stdout;
    bool print_zir_stdout;
    const char *temp_dir;      /* set by compile_file for private temp dirs */
} BuildRequest;

static char *make_temp_dir(Arena *arena) {
#ifdef _WIN32
    char base[MAX_PATH];
    char path[MAX_PATH];
    DWORD n = GetTempPathA(MAX_PATH, base);
    if (n == 0 || n >= MAX_PATH) return NULL;
    if (!GetTempFileNameA(base, "zag", 0, path)) return NULL;
    DeleteFileA(path);
    if (!CreateDirectoryA(path, NULL)) return NULL;
    return arena_strdup(arena, path);
#else
    char tmpl[] = "/tmp/zag-build-XXXXXX";
    char *dir = strdup(tmpl);
    if (!dir) return NULL;
    if (!mkdtemp(dir)) {
        fprintf(stderr, "zag: cannot create a temporary build directory\n");
        free(dir);
        return NULL;
    }
    char *a = arena_strdup(arena, dir);
    free(dir);
    return a;
#endif
}

/* Runs the freshly built program. argv is just the executable path. */
static int run_process(Arena *arena, const char *path) {
    char *argv[2];
    argv[0] = arena_strdup(arena, path);
    argv[1] = NULL;
    return run_program(argv, NULL);
}

/* The core pipeline. On success with `link`, returns the executable path in
 * *out_exe (allocated in arena). Returns EXIT_OK / EXIT_FAIL. */
static int compile_file(Arena *arena, Diag *diag, BuildRequest *req, char **out_exe) {
    const char *file = req->file;

    /* stage 1: read + lex */
    char *src = NULL;
    size_t srclen = 0;
    if (read_entire_file(arena, file, &src, &srclen) != 0) {
        diag_error_file(diag, file, 0, 0, "cannot read source file '%s'", file);
        return EXIT_FAIL;
    }
    double t_lex0 = zag_perf_now_ms();
    TokList *toks = lex_source(arena, file, src, srclen, diag);
    zag_perf_add(ZP_LEX, zag_perf_now_ms() - t_lex0);
    if (diag_has_errors(diag)) { diag_emit(diag, stderr); return EXIT_FAIL; }

    /* stage 2: parse */
    double t_stage = zag_perf_now_ms();
    Program *prog = parse_tokens(arena, toks, file, NULL, diag);
    zag_perf_add(ZP_PARSE, zag_perf_now_ms() - t_stage);
    if (diag_has_errors(diag)) { diag_emit(diag, stderr); return EXIT_FAIL; }

    /* stage 3: modules + semantic analysis */
    t_stage = zag_perf_now_ms();
    ModuleLoader *mods = mod_loader_create(arena, diag, file);
    int semrc = sem_analyze(arena, prog, mods, diag);
    zag_perf_add(ZP_RESOLVE, zag_perf_now_ms() - t_stage);
    if (diag_has_errors(diag)) { diag_emit(diag, stderr); return EXIT_FAIL; }
    (void)semrc;

    if (req->print_zir_stdout || req->emit_zir) {
        /* ZIR may be requested without codegen */
    }

    /* stage 4: ZIR */
    t_stage = zag_perf_now_ms();
    ZModule *zir = zir_gen_module(arena, prog, mods, diag);
    zag_perf_add(ZP_ZIR, zag_perf_now_ms() - t_stage);
    if (diag_has_errors(diag)) { diag_emit(diag, stderr); return EXIT_FAIL; }

    if (req->print_zir_stdout) {
        char *txt = zir_print_module(arena, zir);
        fputs(txt, stdout);
        return EXIT_OK;
    }

    /* stage 5: backend */
    if (zag_llvm_ensure() != 0) {
        diag_error(diag, loc_make(NULL, 0, 0), "%s", zag_llvm_error());
        diag_emit(diag, stderr);
        return EXIT_FAIL;
    }
    bool is_native = true;
    char *triple = resolve_triple(arena, req->target_spec, &is_native);

    char *workdir = req->out_dir ? arena_strdup(arena, req->out_dir) : make_temp_dir(arena);
    if (workdir && !req->out_dir) req->temp_dir = arena_strdup(arena, workdir);
    if (workdir && !dir_exists(workdir)) mkdir_p(workdir);
    if (!workdir) return EXIT_FAIL;

    /* names */
    const char *base = path_basename(file);
    size_t stemlen = strlen(base) - 4;   /* strip ".zag" */
    char stem[256];
    snprintf(stem, sizeof stem, "%.*s", (int)stemlen, base);
    char *exe_name = req->exe_name ? arena_strdup(arena, req->exe_name) : arena_strdup(arena, stem);
#ifdef _WIN32
    if (!str_has_suffix(exe_name, ".exe") && !str_has_suffix(exe_name, ".EXE"))
        exe_name = arena_sprintf(arena, "%s.exe", exe_name);
#endif
#ifdef _WIN32
    char *obj_path = arena_sprintf(arena, "%s/%s.obj", workdir, stem);
#else
    char *obj_path = arena_sprintf(arena, "%s/%s.o", workdir, stem);
#endif
    char *ir_path = arena_sprintf(arena, "%s/%s.ll", workdir, stem);
    /* An explicit -o that carries a directory is used as given, so
     * `-o /tmp/app` and `-o out/app` mean what the user wrote. */
    char *exe_path;
    bool explicit_dir = strchr(exe_name, '/') != NULL
#ifdef _WIN32
                        || strchr(exe_name, '\\') != NULL
#endif
                        ;
    if (explicit_dir) {
        exe_path = exe_name;
        char *exe_dir = path_dirname(arena, exe_path);
        if (exe_dir && exe_dir[0] && !dir_exists(exe_dir)) mkdir_p(exe_dir);
    } else {
        exe_path = arena_sprintf(arena, "%s/%s", workdir, exe_name);
    }

    BackendOptions bopts;
    memset(&bopts, 0, sizeof bopts);
    bopts.opt_level = req->opt_level;
    bopts.triple = triple;
    bopts.out_obj = obj_path;
    bopts.out_ir = req->emit_llvm || req->print_ir_stdout ? ir_path : NULL;
    bopts.module_name = stem;

    t_stage = zag_perf_now_ms();
    if (backend_compile(arena, zir, diag, &bopts) != 0) {
        diag_emit(diag, stderr);
        return EXIT_FAIL;
    }
    zag_perf_add(ZP_LLVM_IR, zag_perf_now_ms() - t_stage);

    if (req->print_ir_stdout) {
        char *ir = NULL;
        size_t irlen = 0;
        if (read_entire_file(arena, ir_path, &ir, &irlen) == 0)
            fputs(ir, stdout);
        return EXIT_OK;
    }

    if (!req->link) {
        /* emit-obj only */
        if (out_exe) *out_exe = obj_path;
        return EXIT_OK;
    }

    /* stage 6: link */
    LinkOptions lopts;
    memset(&lopts, 0, sizeof lopts);
    lopts.obj_path = obj_path;
    lopts.out_exe = exe_path;
    lopts.triple = triple;
    lopts.is_native = is_native;
    t_stage = zag_perf_now_ms();
    if (linker_link(arena, diag, &lopts) != 0) {
        diag_emit(diag, stderr);
        return EXIT_FAIL;
    }
    zag_perf_add(ZP_LINK, zag_perf_now_ms() - t_stage);

    if (out_exe) *out_exe = exe_path;
    return EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* commands                                                             */
/* ------------------------------------------------------------------ */

static int cmd_version(void) {
    printf("Zag v%s (LLVM %s)\n", ZAG_VERSION_STRING, backend_llvm_version());
    return EXIT_OK;
}

static const char *INIT_MAIN_ZAG =
    "fn main() -> i32 {\n"
    "    print(\"Hello, Zag!\");\n"
    "    return 0;\n"
    "}\n";

static const char *INIT_README =
    "# Zag project\n\n"
    "Build:\n\n    zag build main.zag\n\n"
    "Run:\n\n    zag run main.zag\n";

static int cmd_init(const char *name) {
    if (!name || !name[0]) {
        fprintf(stderr, "zag: 'init' requires a project name\n");
        return EXIT_USAGE;
    }
    if (dir_exists(name) || file_exists(name)) {
        fprintf(stderr, "zag: directory '%s' already exists\n", name);
        return EXIT_FAIL;
    }
    if (mkdir_p(name) != 0) {
        fprintf(stderr, "zag: cannot create directory '%s'\n", name);
        return EXIT_FAIL;
    }
    char *main_zag = NULL;
    char *readme = NULL;
    Arena *a = arena_create();
    main_zag = path_join(a, name, "main.zag");
    readme = path_join(a, name, "README.md");
    if (write_entire_file(main_zag, INIT_MAIN_ZAG, strlen(INIT_MAIN_ZAG)) != 0 ||
        write_entire_file(readme, INIT_README, strlen(INIT_README)) != 0) {
        fprintf(stderr, "zag: cannot write project files in '%s'\n", name);
        arena_destroy(a);
        return EXIT_FAIL;
    }
    arena_destroy(a);
    printf("created project '%s' (main.zag, README.md)\n", name);
    return EXIT_OK;
}

static void print_check_report(const CheckOutcome *out) {
    const CacheStats *st = &out->stats;
    printf("cache directory: %s\n", out->cache_dir ? out->cache_dir : "(disabled)");
    printf("cache: %llu lookups, %llu hits, %llu misses, %llu corrupt, %llu writes (%llu write errors)\n",
           (unsigned long long)st->lookups, (unsigned long long)st->hits,
           (unsigned long long)st->misses, (unsigned long long)st->corrupt,
           (unsigned long long)st->writes, (unsigned long long)st->write_errors);
    printf("modules: %llu loaded, %llu parsed, %llu interface hits, %llu body hits, %llu body misses\n",
           (unsigned long long)st->modules, (unsigned long long)st->parsed,
           (unsigned long long)st->interface_hits, (unsigned long long)st->body_hits,
           (unsigned long long)st->body_misses);
    printf("invalidations: %llu (own source changed %llu, dependents of changed "
           "interfaces %llu), rebuilt %llu\n",
           (unsigned long long)(st->invalidated_self + st->invalidated_deps),
           (unsigned long long)st->invalidated_self, (unsigned long long)st->invalidated_deps,
           (unsigned long long)st->parsed);
    printf("manifest no-op hits: %llu\n", (unsigned long long)st->manifest_hits);
    printf("source bytes hashed: %llu\n", (unsigned long long)st->bytes_hashed);
    printf("incremental: %s%s\n", out->used_incremental ? "yes" : "no",
           out->fallback ? " (safe full fallback)" : "");
    printf("memory: peak RSS %.1f MB, arena %.1f MB (%llu chunks, %llu allocations)\n",
           (double)zag_rss_peak_kb() / 1024.0, (double)zag_perf.alloc_bytes / (1024.0 * 1024.0),
           (unsigned long long)zag_perf.chunks, (unsigned long long)zag_perf.allocs);
    printf("timings: total %.2f ms (hash %.2f, load %.2f [lex %.2f, parse %.2f, "
           "module %.2f], body %.2f, write %.2f, fallback %.2f)\n",
           out->total_ms, out->hash_ms, out->load_ms, out->lex_ms, out->parse_ms,
           out->module_ms, out->body_ms, out->write_ms, out->fallback_ms);
}

static int cmd_check(int argc, char **argv) {
    CheckOptions opts;
    memset(&opts, 0, sizeof opts);
    opts.use_cache = true;
    opts.ownership = true;
    opts.low_memory = true;
    const char *file = NULL;

    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--no-cache")) opts.use_cache = false;
        else if (!strcmp(a, "--clear-cache")) opts.clear_cache = true;
        else if (!strcmp(a, "--stats")) opts.stats = true;
        else if (!strcmp(a, "--why")) opts.why = true;
        else if (!strcmp(a, "--timings")) opts.timings = true;
        else if (!strcmp(a, "--no-ownership")) opts.ownership = false;
        else if (!strcmp(a, "--low-memory")) opts.low_memory = true;
        else if (!strcmp(a, "--fast-memory")) opts.fast_memory = true;
        else if (!strcmp(a, "--cache-dir")) {
            if (++i >= argc) { fprintf(stderr, "zag: --cache-dir requires a directory\n"); return EXIT_USAGE; }
            opts.cache_dir = argv[i];
        } else if (!strcmp(a, "--jobs") || !strcmp(a, "-j")) {
            if (++i >= argc) { fprintf(stderr, "zag: --jobs requires a number\n"); return EXIT_USAGE; }
            opts.jobs = atoi(argv[i]);
            if (opts.jobs < 0) opts.jobs = 1;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            print_help(stdout);
            return EXIT_OK;
        } else if (a[0] == '-') {
            fprintf(stderr, "zag: unknown check option '%s'\n", a);
            return EXIT_USAGE;
        } else {
            if (file) { fprintf(stderr, "zag: check takes a single source file\n"); return EXIT_USAGE; }
            file = a;
        }
    }
    if (!file) {
        fprintf(stderr, "zag: check requires one file\n");
        return EXIT_USAGE;
    }
    if (!is_zag_file(file)) return EXIT_USAGE;

    Arena *a = arena_create();
    Diag *diag = diag_create(a);
    CheckOutcome out;
    int rc = incremental_check(a, diag, file, &opts, &out);
    if (diag->count > 0) diag_emit(diag, stderr);
    if (rc == EXIT_OK) printf("%s: ok\n", file);
    if (opts.stats || opts.timings) print_check_report(&out);
    arena_destroy(a);
    return rc;
}

static int cmd_emit_ir(const char *file, int opt_level) {
    if (!is_zag_file(file)) return EXIT_USAGE;
    Arena *a = arena_create();
    Diag *diag = diag_create(a);
    BuildRequest req;
    memset(&req, 0, sizeof req);
    req.file = file;
    req.opt_level = opt_level;
    req.link = false;
    req.print_ir_stdout = true;
    int rc = compile_file(a, diag, &req, NULL);
    arena_destroy(a);
    return rc;
}

static int cmd_emit_zir(const char *file) {
    if (!is_zag_file(file)) return EXIT_USAGE;
    Arena *a = arena_create();
    Diag *diag = diag_create(a);
    BuildRequest req;
    memset(&req, 0, sizeof req);
    req.file = file;
    req.print_zir_stdout = true;
    req.link = false;
    int rc = compile_file(a, diag, &req, NULL);
    arena_destroy(a);
    return rc;
}

/* Opt-in report for `zag build --stats` / `--timings`: stage times and memory,
 * kept out of the normal output. */
static void print_build_report(const char *exe, int rc) {
    printf("stage timings (ms):\n");
    double sum = 0;
    for (int i = 0; i < ZP_COUNT; i++) {
        if (zag_perf.stage_ms[i] <= 0.0) continue;
        printf("  %-14s %8.2f\n", zag_stage_name((ZagStage)i), zag_perf.stage_ms[i]);
        sum += zag_perf.stage_ms[i];
    }
    printf("  %-14s %8.2f\n", "sum", sum);
    printf("memory: peak RSS %.1f MB, arena %.1f MB (%llu chunks, %llu allocations)\n",
           (double)zag_rss_peak_kb() / 1024.0, (double)zag_perf.alloc_bytes / (1024.0 * 1024.0),
           (unsigned long long)zag_perf.chunks, (unsigned long long)zag_perf.allocs);
    if (exe) {
        uint64_t sz = file_size_bytes(exe);
        if (sz) printf("executable: %s (%llu bytes)\n", exe, (unsigned long long)sz);
    }
    (void)rc;
}

static int cmd_build_run(int argc, char **argv, bool run) {
    const char *file = NULL;
    const char *out_name = NULL;
    const char *out_dir = NULL;
    const char *target = NULL;
    int opt = 0;
    bool emit_llvm = false, emit_zir = false, keep_obj = false;
    bool emit_obj_only = false;
    bool report = false;

    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-O0")) opt = 0;
        else if (!strcmp(a, "-O1")) opt = 1;
        else if (!strcmp(a, "-O2")) opt = 2;
        else if (!strcmp(a, "-O3")) opt = 3;
        else if (!strcmp(a, "--release")) opt = 2;
        else if (!strcmp(a, "-o")) {
            if (++i >= argc) { fprintf(stderr, "zag: -o requires an argument\n"); return EXIT_USAGE; }
            out_name = argv[i];
        }
        else if (!strcmp(a, "--out-dir")) {
            if (++i >= argc) { fprintf(stderr, "zag: --out-dir requires an argument\n"); return EXIT_USAGE; }
            out_dir = argv[i];
        }
        else if (!strcmp(a, "--target")) {
            if (++i >= argc) { fprintf(stderr, "zag: --target requires an argument\n"); return EXIT_USAGE; }
            target = argv[i];
        }
        else if (!strcmp(a, "--emit-llvm")) emit_llvm = true;
        else if (!strcmp(a, "--emit-zir")) emit_zir = true;
        else if (!strcmp(a, "--stats") || !strcmp(a, "--timings") || !strcmp(a, "--profile"))
            report = true;
        else if (!strcmp(a, "--emit-obj")) { emit_obj_only = true; keep_obj = true; }
        else if (!strcmp(a, "--emit-obj-only")) { emit_obj_only = true; keep_obj = true; }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { print_help(stdout); return EXIT_OK; }
        else if (a[0] == '-') {
            fprintf(stderr, "zag: unknown option '%s'\n", a);
            return EXIT_USAGE;
        } else {
            if (file) { fprintf(stderr, "zag: unexpected argument '%s'\n", a); return EXIT_USAGE; }
            file = a;
        }
    }
    if (!file) {
        fprintf(stderr, "zag: %s requires a source file\n", run ? "run" : "build");
        return EXIT_USAGE;
    }
    if (!is_zag_file(file)) return EXIT_USAGE;

    Arena *a = arena_create();
    Diag *diag = diag_create(a);
    BuildRequest req;
    memset(&req, 0, sizeof req);
    req.file = file;
    req.opt_level = opt;
    req.exe_name = out_name;
    /* build writes to the current directory by default; run uses a temp dir */
    req.out_dir = out_dir ? out_dir : (run ? NULL : ".");
    req.target_spec = target;
    req.emit_llvm = emit_llvm;
    req.emit_zir = emit_zir;
    req.keep_obj = keep_obj;
    req.link = !emit_obj_only;
    req.run = run;

    char *exe = NULL;
    int rc = compile_file(a, diag, &req, &exe);
    if (report) print_build_report(exe, rc);
    if (rc == EXIT_OK && run && exe) {
        rc = run_process(a, exe);
    }
    if (req.temp_dir && req.temp_dir[0]) {
        /* best-effort cleanup of the private temp dir contents */
        remove_tree(req.temp_dir);
    }
    arena_destroy(a);
    return rc;
}

static char g_exit_detail[128];

/* Append every readable .zag file in `dir` to files/contents. */
static void collect_zag_sources(Arena *a, const char *dir,
                                PtrList *files, PtrList *contents) {
#ifdef _WIN32
    char *pattern = path_join(a, dir, "*.zag");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const char *n = fd.cFileName;
        char *full = path_join(a, dir, n);
        char *src = NULL; size_t sl = 0;
        if (read_entire_file(a, full, &src, &sl) == 0) {
            ptrlist_push(contents, src);
            ptrlist_push(files, full);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        if (!str_has_suffix(n, ".zag")) continue;
        char *full = path_join(a, dir, n);
        char *src = NULL; size_t sl = 0;
        if (read_entire_file(a, full, &src, &sl) == 0) {
            ptrlist_push(contents, src);
            ptrlist_push(files, full);
        }
    }
    closedir(d);
#endif
}

static int cmd_test(const char *dir) {
    const char *testdir = dir ? dir : "tests/integration";
    if (!dir_exists(testdir)) {
        fprintf(stderr, "zag: test directory not found: '%s'\n", testdir);
        fprintf(stderr, "zag: run this from the project root, or pass a directory\n");
        return EXIT_USAGE;
    }

    Arena *a = arena_create();
    PtrList files; ptrlist_init(&files, a);
    PtrList contents; ptrlist_init(&contents, a);
    collect_zag_sources(a, testdir, &files, &contents);
    if (files.count == 0) {
        fprintf(stderr, "zag: no .zag tests found in '%s'\n", testdir);
        arena_destroy(a);
        return EXIT_FAIL;
    }

    /* skip module files (imported by another test, no main of their own) */
    PtrList tests; ptrlist_init(&tests, a);
    for (size_t i = 0; i < files.count; i++) {
        char *tf = (char *)files.items[i];
        /* module/helper files (no entry point of their own) are skipped */
        if (!strstr((char *)contents.items[i], "fn main(")) continue;
        ptrlist_push(&tests, tf);
    }

    int passed = 0, failed = 0;
    for (size_t i = 0; i < tests.count; i++) {
        char *tf = (char *)tests.items[i];
        /* expected output: <test>.zag.out.<os> overrides <test>.zag.out */
#if defined(_WIN32)
        const char *host_os = "windows";
#elif defined(__APPLE__)
        const char *host_os = "macos";
#else
        const char *host_os = "linux";
#endif
        char *exp_os = arena_sprintf(a, "%s.out.%s", tf, host_os);
        char *exp = file_exists(exp_os) ? exp_os : arena_sprintf(a, "%s.out", tf);
        bool has_exp = file_exists(exp);
        char *expected = NULL;
        size_t explen = 0;
        if (has_exp && read_entire_file(a, exp, &expected, &explen) == 0) {
            /* a Windows checkout may hand us CRLF; compare byte output */
            size_t w = 0;
            for (size_t k = 0; k < explen; k++)
                if (expected[k] != '\r') expected[w++] = expected[k];
            expected[w] = '\0';
            explen = w;
        }

        /* compile to temp dir; capture stdout to compare */
        char *tmp = make_temp_dir(a);
        if (!tmp) {
            printf("FAIL %-28s cannot create a temporary directory\n", path_basename(tf));
            failed++;
            continue;
        }
        Diag *diag = diag_create(a);
        BuildRequest req;
        memset(&req, 0, sizeof req);
        req.file = tf;
        req.out_dir = tmp;
        req.link = true;
        char *exe = NULL;
        int rc = compile_file(a, diag, &req, &exe);

        if (rc != EXIT_OK) {
            printf("FAIL %-28s compile error\n", path_basename(tf));
            remove_tree(tmp);
            failed++;
            continue;
        }
        /* run with redirected stdout */
        char *outpath = arena_sprintf(a, "%s/stdout.txt", tmp);
        char *rargv[2];
        rargv[0] = exe;
        rargv[1] = NULL;
        int code = run_program(rargv, outpath);
        char *actual = NULL; size_t actlen = 0;
        read_entire_file(a, outpath, &actual, &actlen);

        /* expected exit code: <test>.zag.code (default 0) */
        char *codefile = arena_sprintf(a, "%s.code", tf);
        int wantcode = 0;
        if (file_exists(codefile)) {
            char *ctext = NULL; size_t cl = 0;
            if (read_entire_file(a, codefile, &ctext, &cl) == 0)
                wantcode = atoi(ctext);
        }

        bool ok = true;
        const char *reason = NULL;
        if (code != wantcode) {
            ok = false;
            reason = "exit code";
            snprintf(g_exit_detail, sizeof g_exit_detail, "expected exit %d, got %d", wantcode, code);
        }
        else if (has_exp && (actlen != explen || memcmp(actual, expected, actlen) != 0)) {
            ok = false; reason = "output";
        }
        if (ok) {
            printf("PASS %-28s\n", path_basename(tf));
            passed++;
        } else {
            printf("FAIL %-28s %s\n", path_basename(tf), reason ? reason : "?");
            if (reason && !strcmp(reason, "output")) {
                printf("  expected: %zu bytes; actual: %zu bytes\n", explen, actlen);
            } else if (reason && !strcmp(reason, "exit code")) {
                printf("  %s\n", g_exit_detail);
            }
            failed++;
        }
        remove_tree(tmp);
    }
    printf("\n%d passed, %d failed, %d total\n", passed, failed, (int)(passed + failed));
    arena_destroy(a);
    return failed ? EXIT_FAIL : EXIT_OK;
}

static int cmd_fmt(int argc, char **argv) {
    bool check_only = false;
    const char *file = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--check")) check_only = true;
        else if (argv[i][0] == '-') {
            fprintf(stderr, "zag: unknown fmt option '%s'\n", argv[i]);
            return EXIT_USAGE;
        } else {
            if (file) { fprintf(stderr, "zag: fmt takes a single file\n"); return EXIT_USAGE; }
            file = argv[i];
        }
    }
    if (!file) { fprintf(stderr, "zag: fmt requires a source file\n"); return EXIT_USAGE; }
    if (!is_zag_file(file)) return EXIT_USAGE;

    Arena *a = arena_create();
    Diag *diag = diag_create(a);
    char *src = NULL; size_t n = 0;
    if (read_entire_file(a, file, &src, &n) != 0) {
        fprintf(stderr, "zag: cannot read '%s'\n", file);
        arena_destroy(a);
        return EXIT_FAIL;
    }
    TokList *toks = lex_source(a, file, src, n, diag);
    if (diag_has_errors(diag)) { diag_emit(diag, stderr); arena_destroy(a); return EXIT_FAIL; }
    Program *prog = parse_tokens(a, toks, file, NULL, diag);
    if (diag_has_errors(diag)) { diag_emit(diag, stderr); arena_destroy(a); return EXIT_FAIL; }

    char *formatted = ast_print_program(a, prog);
    if (check_only) {
        if (strlen(formatted) == n && !memcmp(formatted, src, n)) {
            printf("%s: already formatted\n", file);
            arena_destroy(a);
            return EXIT_OK;
        }
        printf("%s: needs formatting\n", file);
        arena_destroy(a);
        return EXIT_FAIL;
    }
    if (write_entire_file(file, formatted, strlen(formatted)) != 0) {
        fprintf(stderr, "zag: cannot write '%s'\n", file);
        arena_destroy(a);
        return EXIT_FAIL;
    }
    printf("formatted %s\n", file);
    arena_destroy(a);
    return EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* entry                                                                */
/* ------------------------------------------------------------------ */

int cli_main(int argc, char **argv) {
    if (argc < 2) {
        print_help(stderr);
        return EXIT_USAGE;
    }
    const char *cmd = argv[1];
    int restc = argc - 2;
    char **restv = argv + 2;

    if (!strcmp(cmd, "version")) return cmd_version();
    if (!strcmp(cmd, "help") || !strcmp(cmd, "--help") || !strcmp(cmd, "-h")) {
        print_help(stdout);
        return EXIT_OK;
    }
    if (!strcmp(cmd, "init")) return cmd_init(restc ? restv[0] : NULL);
    if (!strcmp(cmd, "check")) return cmd_check(restc, restv);
    if (!strcmp(cmd, "build")) return cmd_build_run(restc, restv, false);
    if (!strcmp(cmd, "run")) return cmd_build_run(restc, restv, true);
    if (!strcmp(cmd, "emit-ir")) return cmd_emit_ir(restc ? restv[0] : NULL, 0);
    if (!strcmp(cmd, "emit-zir")) return cmd_emit_zir(restc ? restv[0] : NULL);
    if (!strcmp(cmd, "test")) return cmd_test(restc ? restv[0] : NULL);
    if (!strcmp(cmd, "fmt")) return cmd_fmt(restc, restv);

    fprintf(stderr, "zag: unknown command '%s'\n", cmd);
    print_help(stderr);
    return EXIT_USAGE;
}
