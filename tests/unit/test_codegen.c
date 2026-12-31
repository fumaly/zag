/* tests/unit/test_codegen.c - code generation unit tests (ZIR + LLVM backend).
 *
 * Compiles small programs to LLVM IR in memory, runs LLVM verification, and
 * inspects the generated IR text for expected constructs.
 */
#include "unit_test.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "semantic/semantic.h"
#include "zir/zir.h"
#include "llvm/backend.h"

#include <llvm-c/Core.h>
#include <llvm-c/Analysis.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

#include "llvm/llvm_dyn.h"

/* full pipeline up to a ZModule */
static ZModule *build_zir(const char *src, Diag **out_diag) {
    static Arena *a = NULL;
    if (!a) { a = arena_create(); types_init(a); }
    Diag *d = diag_create(a);
    *out_diag = d;
    TokList *t = lex_source(a, "test.zag", src, strlen(src), d);
    if (diag_has_errors(d)) return NULL;
    Program *p = parse_tokens(a, t, "test.zag", NULL, d);
    if (diag_has_errors(d)) return NULL;
    ModuleLoader *mods = mod_loader_create(a, d, "test.zag");
    if (sem_analyze(a, p, mods, d) != 0) return NULL;
    return zir_gen_module(a, p, mods, d);
}

static void test_zir_blocks(void) {
    Diag *d = NULL;
    ZModule *m = build_zir("fn main() -> i32 { if true { return 1; } else { return 2; } }", &d);
    UT_CHECK(m != NULL && m->funcs.count == 1);
    if (m && m->funcs.count == 1) {
        ZFunc *f = (ZFunc *)m->funcs.items[0];
        UT_CHECK(f->blocks.count >= 4);   /* entry, then, else, after */
        UT_CHECK(f->blocks.items[0] != NULL);
    }
}

static void test_backend_ir(void) {
    Diag *d = NULL;
    ZModule *m = build_zir("fn add(a: i32, b: i32) -> i32 { return a + b; } fn main() -> i32 { return add(1, 2); }", &d);
    UT_CHECK(m != NULL);
    if (!m) return;
    BackendOptions opts;
    memset(&opts, 0, sizeof opts);
    opts.opt_level = 0;
    opts.triple = "x86_64-unknown-linux-gnu";
    char obj[600], ir[600];
    ut_tmp_path(obj, sizeof obj, "zag_unit_test.o");
    ut_tmp_path(ir, sizeof ir, "zag_unit_test.ll");
    opts.out_obj = obj;
    opts.out_ir = ir;
    opts.module_name = "unittest";
    UT_CHECK(backend_compile(m->arena, m, d, &opts) == 0);
    UT_CHECK(!diag_has_errors(d));
    UT_CHECK(file_exists(obj));

    /* inspect the emitted IR for expected content */
    FILE *f = fopen(ir, "rb");
    UT_CHECK(f != NULL);
    if (f) {
        char buf[65536];
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = '\0';
        fclose(f);
        UT_CHECK(strstr(buf, "define i32 @zagfn_add") != NULL);
        UT_CHECK(strstr(buf, "define i32 @main") != NULL);
        UT_CHECK(strstr(buf, "target triple = \"x86_64-unknown-linux-gnu\"") != NULL);
        UT_CHECK(strstr(buf, "call i32 @zagfn_add") != NULL);
    }
}

static void test_backend_o_levels(void) {
    const char *src = "fn main() -> i32 { let x: i32 = 2 + 3; print(x); return 0; }";
    for (int level = 0; level <= 3; level++) {
        Diag *d = NULL;
        ZModule *m = build_zir(src, &d);
        UT_CHECK(m != NULL);
        if (!m) continue;
        BackendOptions opts;
        memset(&opts, 0, sizeof opts);
        opts.opt_level = level;
        opts.triple = "x86_64-unknown-linux-gnu";
        char obj[600], ir[600];
        ut_tmp_path(obj, sizeof obj, "zag_unit_test_o.o");
        ut_tmp_path(ir, sizeof ir, "zag_unit_test_o.ll");
        opts.out_obj = obj;
        opts.out_ir = ir;
        opts.module_name = "unittest";
        UT_CHECK(backend_compile(m->arena, m, d, &opts) == 0);
    }
}

static void test_optimization_changes_ir(void) {
    /* constant folding: -O2 must eliminate the addition */
    const char *src = "fn main() -> i32 { let x: i32 = 21 + 21; print(x); return x; }";

    Diag *d1 = NULL;
    ZModule *m1 = build_zir(src, &d1);
    BackendOptions o1 = {0};
    o1.opt_level = 0;
    o1.triple = "x86_64-unknown-linux-gnu";
    char o0_obj[600], o0_ir[600];
    ut_tmp_path(o0_obj, sizeof o0_obj, "zag_u_o0.o");
    ut_tmp_path(o0_ir, sizeof o0_ir, "zag_u_o0.ll");
    o1.out_obj = o0_obj;
    o1.out_ir = o0_ir;
    o1.module_name = "t";
    UT_CHECK(m1 && backend_compile(m1->arena, m1, d1, &o1) == 0);

    Diag *d2 = NULL;
    ZModule *m2 = build_zir(src, &d2);
    BackendOptions o2 = {0};
    o2.opt_level = 2;
    o2.triple = "x86_64-unknown-linux-gnu";
    char o2_obj[600], o2_ir[600];
    ut_tmp_path(o2_obj, sizeof o2_obj, "zag_u_o2.o");
    ut_tmp_path(o2_ir, sizeof o2_ir, "zag_u_o2.ll");
    o2.out_obj = o2_obj;
    o2.out_ir = o2_ir;
    o2.module_name = "t";
    UT_CHECK(m2 && backend_compile(m2->arena, m2, d2, &o2) == 0);

    char *ir0 = NULL, *ir2 = NULL;
    size_t n0 = 0, n2 = 0;
    read_entire_file(m1->arena, o0_ir, &ir0, &n0);
    read_entire_file(m2->arena, o2_ir, &ir2, &n2);
    UT_CHECK(ir0 && ir2);
    /* at -O0 locals live in allocas; at -O2 mem2reg promotes them away
     * and the folded constant 42 is used directly */
    UT_CHECK(strstr(ir0, "alloca") != NULL);
    UT_CHECK(strstr(ir2, "42") != NULL);
    UT_CHECK(strstr(ir2, "alloca") == NULL);
}

int main(void) {
    if (zag_llvm_ensure() != 0) {
        fprintf(stderr, "zag: %s\n", zag_llvm_error());
        return 1;
    }
    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();

    test_zir_blocks();
    test_backend_ir();
    test_backend_o_levels();
    test_optimization_changes_ir();
    UT_SUMMARY();
}
