/* backend.c - ZIR -> LLVM IR -> native object code, via the LLVM C API.
 *
 * Notes on representation choices:
 *  - Zag bool lowers to i8 in registers and memory; comparisons produce i1
 *    and are zero-extended immediately;
 *  - Zag str lowers to the struct { ptr, i64 } (UTF-8 slice, len in bytes);
 *  - all pointers are opaque LLVM pointers;
 *  - array indexing and string slicing are bounds-checked; failures call the
 *    runtime trap (clear message + exit code 1), never silent corruption;
 *  - signed integer arithmetic wraps (no `nsw` flags are emitted), shifts
 *    mask the count to the bit width, so overflow is defined in Zag.
 */
#include "backend.h"
#include "../optimizer/optimizer.h"

#include <llvm-c/Core.h>
#include <llvm-c/Analysis.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Error.h>

#include "llvm_dyn.h"

/* ------------------------------------------------------------------ */
/* backend context                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    Arena *arena;
    Diag *diag;
    LLVMContextRef ctx;
    LLVMModuleRef mod;
    LLVMBuilderRef b;
    LLVMTargetDataRef dl;
    const BackendOptions *opts;
    /* struct type cache: qualname -> LLVMTypeRef */
    StrMap sd_cache;
    /* extern fn cache: symbol -> LLVMValueRef */
    StrMap ef_cache;
    int str_global_seq;
    /* current function state */
    LLVMValueRef cur_fn;
    bool cur_ret_void;            /* current function returns void */
    LLVMValueRef *slot_by_id;     /* ZLocal id -> alloca */
    size_t slots_cap;
    LLVMBasicBlockRef *bb_by_id;  /* ZBlock id -> LLVM basic block */
    size_t bbs_cap;
} Bk;

static void bk_diag(Bk *bk, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[1024];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    diag_error(bk->diag, loc_make(NULL, 0, 0), "%s", buf);
}

const char *backend_llvm_version(void) {
    static char buf[128];
    snprintf(buf, sizeof buf, "%d.%d.%d", 19, 1, 1);
    return buf;
}

/* ------------------------------------------------------------------ */
/* type lowering                                                        */
/* ------------------------------------------------------------------ */

static LLVMTypeRef lower_type(Bk *bk, Type *t);

static LLVMTypeRef lower_int(Bk *bk, int bits) {
    return LLVMIntTypeInContext(bk->ctx, (unsigned)bits);
}

static LLVMTypeRef lower_str_type(Bk *bk) {
    LLVMTypeRef fields[2];
    fields[0] = LLVMPointerTypeInContext(bk->ctx, 0);
    fields[1] = LLVMInt64TypeInContext(bk->ctx);
    return LLVMStructTypeInContext(bk->ctx, fields, 2, 0);
}

static LLVMTypeRef lower_struct(Bk *bk, StructDecl *sd) {
    const char *key = sd->qualname ? sd->qualname : sd->name;
    LLVMTypeRef cached = (LLVMTypeRef)strmap_get_cstr(&bk->sd_cache, key);
    if (cached) return cached;
    LLVMTypeRef named = LLVMStructCreateNamed(bk->ctx, key);
    strmap_put(&bk->sd_cache, key, strlen(key), named);

    /* body (fields in declaration order) */
    if (sd->nfields > 0) {
        LLVMTypeRef *fields = (LLVMTypeRef *)arena_alloc(bk->arena, sd->nfields * sizeof(LLVMTypeRef));
        for (size_t i = 0; i < sd->nfields; i++)
            fields[i] = lower_type(bk, sd->fields[i]->ty);
        LLVMStructSetBody(named, fields, (unsigned)sd->nfields, 0);
    } else {
        LLVMStructSetBody(named, NULL, 0, 0);
    }
    return named;
}

static LLVMTypeRef lower_type(Bk *bk, Type *t) {
    if (!t) return LLVMVoidTypeInContext(bk->ctx);
    switch (t->kind) {
    case TY_VOID:  return LLVMVoidTypeInContext(bk->ctx);
    case TY_BOOL:  return LLVMInt8TypeInContext(bk->ctx);
    case TY_INT:   return lower_int(bk, t->bits);
    case TY_FLOAT: return t->bits == 32 ? LLVMFloatTypeInContext(bk->ctx)
                                        : LLVMDoubleTypeInContext(bk->ctx);
    case TY_STR:   return lower_str_type(bk);
    case TY_PTR:   return LLVMPointerTypeInContext(bk->ctx, 0);
    case TY_ARRAY: return LLVMArrayType2(lower_type(bk, t->elem), t->arr_len);
    case TY_STRUCT: return t->sdecl ? lower_struct(bk, t->sdecl) : LLVMVoidTypeInContext(bk->ctx);
    }
    return LLVMVoidTypeInContext(bk->ctx);
}

/* ------------------------------------------------------------------ */
/* runtime declarations                                                 */
/* ------------------------------------------------------------------ */

static LLVMTypeRef fn_type_for(Bk *bk, Type **paramtys, size_t nparams, Type *ret) {
    LLVMTypeRef *ps = (LLVMTypeRef *)arena_alloc(bk->arena, (nparams ? nparams : 1) * sizeof(LLVMTypeRef));
    for (size_t i = 0; i < nparams; i++) ps[i] = lower_type(bk, paramtys[i]);
    LLVMTypeRef r = lower_type(bk, ret);
    return LLVMFunctionType(r, ps, (unsigned)nparams, 0);
}

/* C has no portable aggregate-passing ABI, so an extern function receives
 * every str as ptr+len and returns one through a leading out pointer. */
static LLVMTypeRef extern_fn_type(Bk *bk, FnDecl *fd) {
    size_t maxp = fd->nparams * 2 + 1;
    LLVMTypeRef *ps = (LLVMTypeRef *)arena_alloc(bk->arena, maxp * sizeof(LLVMTypeRef));
    size_t n = 0;
    bool ret_str = type_is_str(fd->ret);
    if (ret_str) ps[n++] = LLVMPointerTypeInContext(bk->ctx, 0);
    for (size_t i = 0; i < fd->nparams; i++) {
        Type *pt = fd->params[i]->ty;
        if (type_is_str(pt)) {
            ps[n++] = LLVMPointerTypeInContext(bk->ctx, 0);
            ps[n++] = LLVMInt64TypeInContext(bk->ctx);
        } else {
            ps[n++] = lower_type(bk, pt);
        }
    }
    LLVMTypeRef r = ret_str ? LLVMVoidTypeInContext(bk->ctx) : lower_type(bk, fd->ret);
    return LLVMFunctionType(r, ps, (unsigned)n, 0);
}

static LLVMValueRef ensure_extern_fn(Bk *bk, FnDecl *fd) {
    LLVMValueRef cached = (LLVMValueRef)strmap_get_cstr(&bk->ef_cache, fd->symbol);
    if (cached) return cached;
    LLVMValueRef fn = LLVMGetNamedFunction(bk->mod, fd->symbol);
    if (!fn) {
        LLVMTypeRef fnty = extern_fn_type(bk, fd);
        fn = LLVMAddFunction(bk->mod, fd->symbol, fnty);
    }
    strmap_put(&bk->ef_cache, fd->symbol, strlen(fd->symbol), fn);
    return fn;
}

/* internal runtime helpers used by the backend itself.
 * NOTE: with opaque pointers, LLVMTypeOf(function) returns a pointer, so
 * every call site must carry the function type explicitly. Function types
 * are context-uniqued, so re-deriving them is free. */
typedef struct { LLVMValueRef fn; LLVMTypeRef fnty; } RtFn;

static RtFn rt_fn(Bk *bk, const char *name, Type **ptys, size_t np, Type *ret) {
    RtFn r;
    r.fnty = fn_type_for(bk, ptys, np, ret);
    r.fn = LLVMGetNamedFunction(bk->mod, name);
    if (!r.fn) r.fn = LLVMAddFunction(bk->mod, name, r.fnty);
    return r;
}

/* helper: call with an explicitly derived function type */
static LLVMValueRef call_rt(Bk *bk, RtFn r, LLVMValueRef *args, unsigned n) {
    return LLVMBuildCall2(bk->b, r.fnty, r.fn, args, n, "");
}

/* Attribute kinds are looked up by name so a declaration the installed LLVM
 * does not know is skipped instead of failing the build. */
static void attr_enum(Bk *bk, LLVMValueRef fn, LLVMAttributeIndex idx,
                      const char *name) {
    unsigned kind = LLVMGetEnumAttributeKindForName(name, strlen(name));
    if (!kind) return;
    LLVMAddAttributeAtIndex(fn, idx, LLVMCreateEnumAttribute(bk->ctx, kind, 0));
}

/* Describes a runtime helper to LLVM: `nocap` lists 1-based parameters that
 * the callee does not capture. Without this the backend must keep an out
 * parameter in memory, which puts an alloca in every string-append loop. */
static RtFn rt_shape(Bk *bk, RtFn r, const unsigned char *nocap, bool noreturn) {
    attr_enum(bk, r.fn, LLVMAttributeFunctionIndex, "nounwind");
    if (noreturn) attr_enum(bk, r.fn, LLVMAttributeFunctionIndex, "noreturn");
    if (nocap)
        for (size_t i = 0; nocap[i]; i++) attr_enum(bk, r.fn, nocap[i], "nocapture");
    return r;
}

/* void zag_print_str(const char*, long long) */
static RtFn rt_print_str(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 2 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), false);
    pt[1] = ty_i64();
    return rt_shape(bk, rt_fn(bk, "zag_print_str", pt, 2, ty_void()), NULL, false);
}

static RtFn rt_print_int(Bk *bk, bool unsign) {
    Type **pt = (Type **)arena_alloc(bk->arena, 1 * sizeof(Type *));
    pt[0] = ty_i64();
    return rt_shape(bk, rt_fn(bk, unsign ? "zag_print_u64" : "zag_print_i64", pt, 1, ty_void()),
                    NULL, false);
}

static RtFn rt_print_f64(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 1 * sizeof(Type *));
    pt[0] = ty_f64();
    return rt_shape(bk, rt_fn(bk, "zag_print_f64", pt, 1, ty_void()), NULL, false);
}

static RtFn rt_print_bool(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 1 * sizeof(Type *));
    pt[0] = ty_bool();
    return rt_shape(bk, rt_fn(bk, "zag_print_bool", pt, 1, ty_void()), NULL, false);
}

static RtFn rt_alloc(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 2 * sizeof(Type *));
    pt[0] = ty_i64();
    pt[1] = ty_i64();
    return rt_shape(bk, rt_fn(bk, "zag_alloc", pt, 2, ty_ptr(bk->arena, ty_u8(), false)),
                    NULL, false);
}

static RtFn rt_free(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 1 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), true);
    static const unsigned char free_nocap[] = {1, 0};
    return rt_shape(bk, rt_fn(bk, "zag_free", pt, 1, ty_void()), free_nocap, false);
}

/* The runtime returns only the buffer; the result length is the sum of the
 * operand lengths, so the caller never needs an out-parameter stack slot. */
static RtFn rt_str_concat(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 4 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), false);
    pt[1] = ty_i64();
    pt[2] = ty_ptr(bk->arena, ty_u8(), false);
    pt[3] = ty_i64();
    static const unsigned char concat_nocap[] = {1, 3, 0};
    return rt_shape(bk, rt_fn(bk, "zag_str_concat", pt, 4, ty_ptr(bk->arena, ty_u8(), true)),
                    concat_nocap, false);
}

static RtFn rt_str_concat_owned(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 5 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), false);
    pt[1] = ty_i64();
    pt[2] = ty_ptr(bk->arena, ty_u8(), false);
    pt[3] = ty_i64();
    pt[4] = ty_bool();
    static const unsigned char concat_nocap[] = {1, 3, 0};
    return rt_shape(bk, rt_fn(bk, "zag_str_concat_owned", pt, 5, ty_ptr(bk->arena, ty_u8(), true)),
                    concat_nocap, false);
}

static RtFn rt_str_eq(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 4 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), false);
    pt[1] = ty_i64();
    pt[2] = ty_ptr(bk->arena, ty_u8(), false);
    pt[3] = ty_i64();
    static const unsigned char eq_nocap[] = {1, 3, 0};
    return rt_shape(bk, rt_fn(bk, "zag_str_eq", pt, 4, ty_bool()), eq_nocap, false);
}

static RtFn rt_bounds_fail(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 4 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), false);   /* file */
    pt[1] = ty_i64();                             /* line */
    pt[2] = ty_i64();                             /* length */
    pt[3] = ty_i64();                             /* index */
    return rt_shape(bk, rt_fn(bk, "zag_bounds_fail", pt, 4, ty_void()), NULL, true);
}

static RtFn rt_slice_fail(Bk *bk) {
    Type **pt = (Type **)arena_alloc(bk->arena, 4 * sizeof(Type *));
    pt[0] = ty_ptr(bk->arena, ty_u8(), false);  /* file */
    pt[1] = ty_i64();                             /* line */
    pt[2] = ty_i64();                             /* lo */
    pt[3] = ty_i64();                             /* hi */
    return rt_shape(bk, rt_fn(bk, "zag_slice_fail", pt, 4, ty_void()), NULL, true);
}

/* ------------------------------------------------------------------ */
/* value helpers                                                        */
/* ------------------------------------------------------------------ */

static LLVMValueRef vof(ZVal *v) { return v ? (LLVMValueRef)v->lowered : NULL; }

static LLVMValueRef slot_of(ZLocal *l) { return l ? (LLVMValueRef)l->lowered : NULL; }

static LLVMTypeRef ity64(Bk *bk) { return LLVMInt64TypeInContext(bk->ctx); }
static LLVMTypeRef ity1(Bk *bk)  { return LLVMIntTypeInContext(bk->ctx, 1); }

/* bool i8 -> i1 for branches/conditions */
static LLVMValueRef bool_to_i1(Bk *bk, LLVMValueRef v) {
    if (LLVMGetTypeKind(LLVMTypeOf(v)) == LLVMIntegerTypeKind) {
        unsigned bits = LLVMGetIntTypeWidth(LLVMTypeOf(v));
        if (bits == 1) return v;
    }
    LLVMValueRef zero = LLVMConstInt(LLVMTypeOf(v), 0, 0);
    return LLVMBuildICmp(bk->b, LLVMIntNE, v, zero, "b2i1");
}

/* i1 -> i8 */
static LLVMValueRef i1_to_bool(Bk *bk, LLVMValueRef v) {
    if (LLVMGetTypeKind(LLVMTypeOf(v)) == LLVMIntegerTypeKind) {
        unsigned bits = LLVMGetIntTypeWidth(LLVMTypeOf(v));
        if (bits == 8) return v;
    }
    return LLVMBuildZExt(bk->b, v, LLVMInt8TypeInContext(bk->ctx), "i1tob");
}

/* widen an integer value to i64 (signed or unsigned extension) */
static LLVMValueRef int_to_i64(Bk *bk, LLVMValueRef v, bool is_signed) {
    LLVMTypeRef t = LLVMTypeOf(v);
    unsigned bits = LLVMGetIntTypeWidth(t);
    if (bits == 64) return v;
    if (bits == 1) return LLVMBuildZExt(bk->b, v, ity64(bk), "w");
    if (is_signed) return LLVMBuildSExt(bk->b, v, ity64(bk), "w");
    return LLVMBuildZExt(bk->b, v, ity64(bk), "w");
}

/* a str value's ptr component (index 0) */
static LLVMValueRef str_ptr(Bk *bk, LLVMValueRef str) {
    return LLVMBuildExtractValue(bk->b, str, 0, "sptr");
}

static LLVMValueRef str_len(Bk *bk, LLVMValueRef str) {
    return LLVMBuildExtractValue(bk->b, str, 1, "slen");
}

/* build a {ptr,len} struct value */
static LLVMValueRef str_make(Bk *bk, LLVMValueRef p, LLVMValueRef l) {
    LLVMValueRef u = LLVMGetUndef(lower_str_type(bk));
    LLVMValueRef v0 = LLVMBuildInsertValue(bk->b, u, p, 0, "");
    return LLVMBuildInsertValue(bk->b, v0, l, 1, "str");
}

/* create the global constant for a UTF-8 literal; returns {ptr,len} value */
static LLVMValueRef make_str_const(Bk *bk, const char *bytes, size_t len) {
    char name[32];
    snprintf(name, sizeof name, ".str%d", bk->str_global_seq++);
    /* backing storage is NUL-terminated so the C runtime can print the
     * bytes directly; the NUL is invisible to Zag (str length stays `len`) */
    size_t n1 = len + 1;
    char *zbytes = (char *)arena_alloc(bk->arena, n1);
    memcpy(zbytes, bytes, len);
    zbytes[len] = '\0';
    LLVMTypeRef arrty = LLVMArrayType2(LLVMInt8TypeInContext(bk->ctx), n1);
    LLVMValueRef data = LLVMConstStringInContext2(bk->ctx, zbytes, n1, /*DontNullTerminate*/1);
    LLVMValueRef g = LLVMAddGlobal(bk->mod, arrty, name);
    LLVMSetInitializer(g, data);
    LLVMSetGlobalConstant(g, 1);
    LLVMSetLinkage(g, LLVMPrivateLinkage);
    LLVMSetUnnamedAddress(g, LLVMGlobalUnnamedAddr);
    LLVMValueRef idx = LLVMConstInt(LLVMInt64TypeInContext(bk->ctx), 0, 0);
    LLVMValueRef ptr = LLVMConstGEP2(arrty, g, &idx, 1);
    LLVMValueRef l = LLVMConstInt(LLVMInt64TypeInContext(bk->ctx), len, 0);
    /* constant struct { ptr, len } */
    LLVMValueRef parts[2] = { ptr, l };
    return LLVMConstStructInContext(bk->ctx, parts, 2, 0);
}

/* ------------------------------------------------------------------ */
/* trap emission                                                        */
/* ------------------------------------------------------------------ */

/* emits: if (bad) { call trap(...); unreachable; } ; continues in new block */
static void emit_trap_guard(Bk *bk, LLVMValueRef bad, RtFn trap,
                            LLVMValueRef *trap_args, unsigned nargs, Loc loc) {
    LLVMBasicBlockRef cur = LLVMGetInsertBlock(bk->b);
    LLVMBasicBlockRef trapb = LLVMAppendBasicBlockInContext(bk->ctx, bk->cur_fn, "trap");
    LLVMBasicBlockRef contb = LLVMAppendBasicBlockInContext(bk->ctx, bk->cur_fn, "ok");
    LLVMBuildCondBr(bk->b, bool_to_i1(bk, bad), trapb, contb);

    LLVMPositionBuilderAtEnd(bk->b, trapb);
    LLVMValueRef filestr = make_str_const(bk, loc.file ? loc.file : "?", strlen(loc.file ? loc.file : "?"));
    LLVMValueRef filearg = str_ptr(bk, filestr);
    LLVMValueRef linearg = LLVMConstInt(ity64(bk), (unsigned long long)(loc.line ? loc.line : 0), 1);
    LLVMValueRef allargs[8];
    unsigned n = 0;
    allargs[n++] = filearg;
    allargs[n++] = linearg;
    for (unsigned i = 0; i < nargs && n < 8; i++) allargs[n++] = trap_args[i];
    LLVMBuildCall2(bk->b, trap.fnty, trap.fn, allargs, n, "");
    LLVMBuildUnreachable(bk->b);

    LLVMPositionBuilderAtEnd(bk->b, contb);
    (void)cur;
}

/* ------------------------------------------------------------------ */
/* instruction lowering                                                 */
/* ------------------------------------------------------------------ */

static LLVMValueRef lower_binop(Bk *bk, ZInstr *i) {
    BinOp op = i->binop;
    LLVMValueRef l = vof(i->a), r = vof(i->b);
    Type *ty = i->ty;

    /* string concatenation */
    if (type_is_str(ty) && op == BIN_ADD) {
        bool reuse = i->append_owned && i->owned_local && i->owned_local->lowered_owned;
        RtFn fn = reuse ? rt_str_concat_owned(bk) : rt_str_concat(bk);
        LLVMValueRef llen = str_len(bk, l);
        LLVMValueRef rlen = str_len(bk, r);
        LLVMValueRef args[5];
        args[0] = str_ptr(bk, l);
        args[1] = llen;
        args[2] = str_ptr(bk, r);
        args[3] = rlen;
        unsigned nargs = 4;
        if (reuse) {
            LLVMValueRef bit = LLVMBuildLoad2(bk->b, LLVMInt1TypeInContext(bk->ctx),
                                             (LLVMValueRef)i->owned_local->lowered_owned, "own");
            args[4] = i1_to_bool(bk, bit);
            nargs = 5;
        }
        LLVMValueRef p = LLVMBuildCall2(bk->b, fn.fnty, fn.fn, args, nargs, "concat");
        if (reuse)
            LLVMBuildStore(bk->b, LLVMConstInt(LLVMInt1TypeInContext(bk->ctx), 1, 0),
                           (LLVMValueRef)i->owned_local->lowered_owned);
        LLVMValueRef len = LLVMBuildAdd(bk->b, llen, rlen, "concat.len");
        return str_make(bk, p, len);
    }

    if (type_is_float(ty)) {
        switch (op) {
        case BIN_ADD: return LLVMBuildFAdd(bk->b, l, r, "add");
        case BIN_SUB: return LLVMBuildFSub(bk->b, l, r, "sub");
        case BIN_MUL: return LLVMBuildFMul(bk->b, l, r, "mul");
        case BIN_DIV: return LLVMBuildFDiv(bk->b, l, r, "div");
        default: break;
        }
        bk_diag(bk, "float operator %s is not supported", binop_name(op));
        return l;
    }

    /* integers (and bool as i8) */
    switch (op) {
    case BIN_ADD:  return LLVMBuildAdd(bk->b, l, r, "add");
    case BIN_SUB:  return LLVMBuildSub(bk->b, l, r, "sub");
    case BIN_MUL:  return LLVMBuildMul(bk->b, l, r, "mul");
    case BIN_DIV:  return ty->is_signed ? LLVMBuildSDiv(bk->b, l, r, "div")
                                        : LLVMBuildUDiv(bk->b, l, r, "div");
    case BIN_MOD:  return ty->is_signed ? LLVMBuildSRem(bk->b, l, r, "rem")
                                        : LLVMBuildURem(bk->b, l, r, "rem");
    case BIN_BITAND: return LLVMBuildAnd(bk->b, l, r, "and");
    case BIN_BITOR:  return LLVMBuildOr(bk->b, l, r, "or");
    case BIN_BITXOR: return LLVMBuildXor(bk->b, l, r, "xor");
    case BIN_SHL: {
        /* mask shift count to the bit width: defined semantics */
        unsigned width = (unsigned)ty->bits;
        LLVMValueRef mask = LLVMConstInt(LLVMTypeOf(r), width - 1, 0);
        LLVMValueRef cnt = LLVMBuildAnd(bk->b, r, mask, "cnt");
        return LLVMBuildShl(bk->b, l, cnt, "shl");
    }
    case BIN_SHR: {
        unsigned width = (unsigned)ty->bits;
        LLVMValueRef mask = LLVMConstInt(LLVMTypeOf(r), width - 1, 0);
        LLVMValueRef cnt = LLVMBuildAnd(bk->b, r, mask, "cnt");
        return ty->is_signed ? LLVMBuildAShr(bk->b, l, cnt, "shr")
                             : LLVMBuildLShr(bk->b, l, cnt, "shr");
    }
    default: break;
    }
    bk_diag(bk, "operator %s is not implemented for this operand type", binop_name(op));
    return l;
}

static LLVMValueRef lower_cmp(Bk *bk, ZInstr *i) {
    BinOp op = i->binop;
    LLVMValueRef l = vof(i->a), r = vof(i->b);
    Type *ty = i->ty;   /* operand type */

    /* string equality: content comparison */
    if (type_is_str(ty)) {
        RtFn fn = rt_str_eq(bk);
        LLVMValueRef args[4];
        args[0] = str_ptr(bk, l);
        args[1] = str_len(bk, l);
        args[2] = str_ptr(bk, r);
        args[3] = str_len(bk, r);
        LLVMValueRef eq = LLVMBuildCall2(bk->b, fn.fnty, fn.fn, args, 4, "streq");
        if (op == BIN_EQ) return i1_to_bool(bk, eq);
        if (op == BIN_NE) {
            LLVMValueRef ne = LLVMBuildICmp(bk->b, LLVMIntEQ, eq, LLVMConstInt(LLVMTypeOf(eq), 0, 0), "ne");
            return i1_to_bool(bk, ne);
        }
        bk_diag(bk, "only == and != are supported for strings");
        return i1_to_bool(bk, eq);
    }

    LLVMIntPredicate ip;
    if (type_is_float(ty)) {
        LLVMRealPredicate rp;
        switch (op) {
        case BIN_EQ: rp = LLVMRealOEQ; break;
        case BIN_NE: rp = LLVMRealONE; break;
        case BIN_LT: rp = LLVMRealOLT; break;
        case BIN_GT: rp = LLVMRealOGT; break;
        case BIN_LE: rp = LLVMRealOLE; break;
        case BIN_GE: rp = LLVMRealOGE; break;
        default: rp = LLVMRealOEQ; break;
        }
        LLVMValueRef c = LLVMBuildFCmp(bk->b, rp, l, r, "fcmp");
        return i1_to_bool(bk, c);
    }

    bool sg = ty->is_signed;
    switch (op) {
    case BIN_EQ: ip = LLVMIntEQ; break;
    case BIN_NE: ip = LLVMIntNE; break;
    case BIN_LT: ip = sg ? LLVMIntSLT : LLVMIntULT; break;
    case BIN_GT: ip = sg ? LLVMIntSGT : LLVMIntUGT; break;
    case BIN_LE: ip = sg ? LLVMIntSLE : LLVMIntULE; break;
    case BIN_GE: ip = sg ? LLVMIntSGE : LLVMIntUGE; break;
    default: ip = LLVMIntEQ; break;
    }
    LLVMValueRef c = LLVMBuildICmp(bk->b, ip, l, r, "icmp");
    return i1_to_bool(bk, c);
}

static LLVMValueRef lower_cast(Bk *bk, ZInstr *i) {
    LLVMValueRef v = vof(i->a);
    Type *from = i->from, *to = i->ty;
    LLVMTypeRef ft = LLVMTypeOf(v), tt = lower_type(bk, to);

    if (type_is_bool(from)) {
        /* bool -> numeric */
        LLVMValueRef i1 = bool_to_i1(bk, v);
        if (type_is_bool(to)) return v;
        if (type_is_float(to)) {
            LLVMValueRef iv = LLVMBuildZExt(bk->b, i1, LLVMInt8TypeInContext(bk->ctx), "b2i");
            return LLVMBuildSIToFP(bk->b, iv, tt, "cast");
        }
        return LLVMBuildZExt(bk->b, i1, tt, "cast");
    }
    if (type_is_bool(to)) {
        /* numeric -> bool */
        LLVMValueRef zero = LLVMConstInt(ft, 0, 0);
        LLVMValueRef c;
        if (type_is_float(from)) c = LLVMBuildFCmp(bk->b, LLVMRealONE, v, LLVMConstReal(ft, 0.0), "nz");
        else c = LLVMBuildICmp(bk->b, LLVMIntNE, v, zero, "nz");
        return i1_to_bool(bk, c);
    }
    if (type_is_integer(from) && type_is_integer(to)) {
        unsigned fb = from->bits, tb = to->bits;
        if (fb == tb) return v;
        if (tb < fb) return LLVMBuildTrunc(bk->b, v, tt, "cast");
        return from->is_signed ? LLVMBuildSExt(bk->b, v, tt, "cast")
                               : LLVMBuildZExt(bk->b, v, tt, "cast");
    }
    if (type_is_integer(from) && type_is_float(to)) {
        return from->is_signed ? LLVMBuildSIToFP(bk->b, v, tt, "cast")
                               : LLVMBuildUIToFP(bk->b, v, tt, "cast");
    }
    if (type_is_float(from) && type_is_integer(to)) {
        return to->is_signed ? LLVMBuildFPToSI(bk->b, v, tt, "cast")
                             : LLVMBuildFPToUI(bk->b, v, tt, "cast");
    }
    if (type_is_float(from) && type_is_float(to)) {
        return (from->bits == 32 && to->bits == 64) ? LLVMBuildFPExt(bk->b, v, tt, "cast")
                                                    : LLVMBuildFPTrunc(bk->b, v, tt, "cast");
    }
    bk_diag(bk, "unsupported cast");
    return v;
}

/* string literal with byte length checks on slicing */
static LLVMValueRef lower_slice(Bk *bk, ZInstr *i) {
    LLVMValueRef base = vof(i->a);
    LLVMValueRef lo = vof(i->b), hi = vof(i->c);
    bool lo_signed = i->b->ty->is_signed, hi_signed = i->c->ty->is_signed;

    LLVMValueRef lo64 = int_to_i64(bk, lo, lo_signed);
    LLVMValueRef hi64 = int_to_i64(bk, hi, hi_signed);
    LLVMValueRef len = str_len(bk, base);

    /* bounds: lo >= 0 (if signed), lo <= hi, hi <= len */
    LLVMValueRef zero = LLVMConstInt(ity64(bk), 0, 0);
    LLVMValueRef bad = LLVMConstInt(ity1(bk), 0, 0);
    if (lo_signed) {
        LLVMValueRef neglo = LLVMBuildICmp(bk->b, LLVMIntSLT, lo64, zero, "neglo");
        bad = LLVMBuildOr(bk->b, bad, neglo, "bad");
    }
    LLVMValueRef lo_le_hi = LLVMBuildICmp(bk->b, LLVMIntSLE, lo64, hi64, "lohi");
    LLVMValueRef hi_le_len = LLVMBuildICmp(bk->b, LLVMIntSLE, hi64, len, "hilen");
    LLVMValueRef inrange = LLVMBuildAnd(bk->b, lo_le_hi, hi_le_len, "inrange");
    LLVMValueRef notin = LLVMBuildICmp(bk->b, LLVMIntEQ, inrange, LLVMConstInt(LLVMTypeOf(inrange), 0, 0), "notin");
    bad = LLVMBuildOr(bk->b, bad, notin, "bad");

    RtFn fn = rt_slice_fail(bk);
    LLVMValueRef trapargs[2] = { lo64, hi64 };
    emit_trap_guard(bk, bad, fn, trapargs, 2, i->loc);

    /* new slice */
    LLVMValueRef p = str_ptr(bk, base);
    LLVMValueRef idx0 = LLVMConstInt(ity64(bk), 0, 0);
    LLVMValueRef newp = LLVMBuildGEP2(bk->b, LLVMInt8TypeInContext(bk->ctx), p, &lo64, 1, "slice.p");
    (void)idx0;
    LLVMValueRef newlen = LLVMBuildSub(bk->b, hi64, lo64, "slice.len");
    return str_make(bk, newp, newlen);
}

static LLVMValueRef lower_indexaddr(Bk *bk, ZInstr *i) {
    LLVMValueRef baseaddr = vof(i->a);
    LLVMValueRef idx = vof(i->b);
    Type *idxty = i->b->ty;
    bool idx_signed = idxty->is_signed;

    LLVMValueRef idx64 = int_to_i64(bk, idx, idx_signed);
    LLVMValueRef zero = LLVMConstInt(ity64(bk), 0, 0);
    LLVMValueRef bad = LLVMConstInt(ity1(bk), 0, 0);
    if (idx_signed) {
        LLVMValueRef neg = LLVMBuildICmp(bk->b, LLVMIntSLT, idx64, zero, "negidx");
        bad = LLVMBuildOr(bk->b, bad, neg, "bad");
    }
    if (i->arr_len > 0) {
        LLVMValueRef len = LLVMConstInt(ity64(bk), i->arr_len, 0);
        LLVMValueRef oob = LLVMBuildICmp(bk->b, LLVMIntUGE, idx64, len, "oob");
        bad = LLVMBuildOr(bk->b, bad, oob, "bad");
    }

    if (LLVMGetTypeKind(LLVMTypeOf(bad)) == LLVMIntegerTypeKind && LLVMGetIntTypeWidth(LLVMTypeOf(bad)) == 1) {
        RtFn fn = rt_bounds_fail(bk);
        LLVMValueRef trapargs[2];
        trapargs[0] = LLVMConstInt(ity64(bk), i->arr_len, 0);
        trapargs[1] = idx64;
        emit_trap_guard(bk, bad, fn, trapargs, 2, i->loc);
    }

    /* the address points at elements of the instruction's result type
     * (a pointer to the element type) */
    Type *elemty = i->result->ty ? i->result->ty->pointee : NULL;
    LLVMTypeRef elemll = lower_type(bk, elemty);
    LLVMValueRef idxs[1] = { idx64 };
    return LLVMBuildGEP2(bk->b, elemll, baseaddr, idxs, 1, "elem");
}

/* extract the OS/arch from an LLVM triple for the platform module */
static const char *triple_os(const char *triple) {
    if (strstr(triple, "linux")) return "linux";
    if (strstr(triple, "windows")) return "windows";
    if (strstr(triple, "darwin") || strstr(triple, "macos") || strstr(triple, "apple")) return "macos";
    return "unknown";
}

static const char *triple_arch(const char *triple) {
    if (triple[0] == 'x' && strstr(triple, "86_64")) return "x86_64";
    if (!strncmp(triple, "aarch64", 7)) return "aarch64";
    if (!strncmp(triple, "arm64", 5)) return "aarch64";
    return "unknown";
}

static LLVMValueRef lower_call_builtin(Bk *bk, ZInstr *i) {
    switch (i->builtin) {
    case BI_SIZEOF: {
        if (!i->alloc_elem) return NULL;
        LLVMTypeRef ty = lower_type(bk, i->alloc_elem);
        unsigned long long size = LLVMABISizeOfType(bk->dl, ty);
        return LLVMConstInt(LLVMInt64TypeInContext(bk->ctx), size, 0);
    }
    case BI_PRINT: {
        ZVal *arg = (i->args.count >= 1) ? (ZVal *)i->args.items[0] : NULL;
        if (!arg) return NULL;
        LLVMValueRef v = vof(arg);
        Type *at = arg->ty;
        if (type_is_str(at)) {
            RtFn fn = rt_print_str(bk);
            LLVMValueRef args[2] = { str_ptr(bk, v), str_len(bk, v) };
            return call_rt(bk, fn, args, 2);
        }
        if (type_is_bool(at)) {
            RtFn fn = rt_print_bool(bk);
            return call_rt(bk, fn, &v, 1);
        }
        if (type_is_float(at)) {
            RtFn fn = rt_print_f64(bk);
            if (at->bits == 32) {
                LLVMValueRef d = LLVMBuildFPExt(bk->b, v, LLVMDoubleTypeInContext(bk->ctx), "d");
                return call_rt(bk, fn, &d, 1);
            }
            return call_rt(bk, fn, &v, 1);
        }
        RtFn fn = rt_print_int(bk, !at->is_signed);
        LLVMValueRef w = int_to_i64(bk, v, at->is_signed);
        return call_rt(bk, fn, &w, 1);
    }
    case BI_FREE: {
        ZVal *arg = (i->args.count >= 1) ? (ZVal *)i->args.items[0] : NULL;
        if (!arg) return NULL;
        LLVMValueRef v = vof(arg);
        RtFn fn = rt_free(bk);
        if (type_is_str(arg->ty)) {
            LLVMValueRef p = str_ptr(bk, v);
            return call_rt(bk, fn, &p, 1);
        }
        return call_rt(bk, fn, &v, 1);
    }
    case BI_ALLOC: {
        ZVal *cnt = (i->args.count >= 1) ? (ZVal *)i->args.items[0] : NULL;
        if (!cnt || !i->alloc_elem) return NULL;
        LLVMValueRef n = vof(cnt);
        Type *elem = i->alloc_elem;
        LLVMTypeRef eleml = lower_type(bk, elem);
        unsigned long long esize = LLVMABISizeOfType(bk->dl, eleml);
        unsigned ealign = LLVMABIAlignmentOfType(bk->dl, eleml);
        LLVMValueRef n64 = int_to_i64(bk, n, cnt->ty->is_signed);
        LLVMValueRef size = LLVMBuildMul(bk->b, n64, LLVMConstInt(ity64(bk), esize, 0), "size");
        LLVMValueRef align = LLVMConstInt(ity64(bk), ealign, 0);
        RtFn fn = rt_alloc(bk);
        LLVMValueRef args[2] = { size, align };
        return call_rt(bk, fn, args, 2);
    }
    default:
        bk_diag(bk, "unhandled builtin %d in backend", i->builtin);
        return NULL;
    }
}

static void lower_instr(Bk *bk, ZInstr *i) {
    switch (i->op) {
    case ZI_CONST: {
        switch (i->lit.kind) {
        case ZLIT_INT: {
            LLVMTypeRef t = lower_type(bk, i->result->ty);
            unsigned long long n = i->lit.ival;
            if (i->lit.bneg) n = (unsigned long long)(-(long long)n);
            i->result->lowered = (void *)LLVMConstInt(t, n, /*SignExtend*/1);
            break;
        }
        case ZLIT_FLOAT:
            i->result->lowered = (void *)LLVMConstReal(lower_type(bk, i->result->ty), i->lit.fval);
            break;
        case ZLIT_BOOL:
            i->result->lowered = (void *)LLVMConstInt(LLVMInt8TypeInContext(bk->ctx), i->lit.ival ? 1 : 0, 0);
            break;
        case ZLIT_STR:
            i->result->lowered = (void *)make_str_const(bk, i->lit.bytes, i->lit.bytes_len);
            break;
        }
        break;
    }
    case ZI_LOCALADDR:
        i->result->lowered = (void *)slot_of(i->local);
        break;
    case ZI_LOAD:
        i->result->lowered = (void *)LLVMBuildLoad2(bk->b, lower_type(bk, i->result->ty), vof(i->a), "ld");
        break;
    case ZI_STORE:
        LLVMBuildStore(bk->b, vof(i->b), vof(i->a));
        break;
    case ZI_BINOP:
        i->result->lowered = (void *)lower_binop(bk, i);
        break;
    case ZI_OWN_SET:
        if (i->local && i->local->lowered_owned)
            LLVMBuildStore(bk->b, LLVMConstInt(LLVMInt1TypeInContext(bk->ctx), i->own_value ? 1 : 0, 0),
                           (LLVMValueRef)i->local->lowered_owned);
        break;
    case ZI_CMP:
        i->result->lowered = (void *)lower_cmp(bk, i);
        break;
    case ZI_NOT: {
        LLVMValueRef z = LLVMConstInt(LLVMTypeOf(vof(i->a)), 0, 0);
        LLVMValueRef c = LLVMBuildICmp(bk->b, LLVMIntEQ, vof(i->a), z, "not");
        i->result->lowered = (void *)i1_to_bool(bk, c);
        break;
    }
    case ZI_BITNOT:
        i->result->lowered = (void *)LLVMBuildNot(bk->b, vof(i->a), "bnot");
        break;
    case ZI_NEG: {
        if (type_is_float(i->result->ty))
            i->result->lowered = (void *)LLVMBuildFNeg(bk->b, vof(i->a), "neg");
        else
            i->result->lowered = (void *)LLVMBuildNeg(bk->b, vof(i->a), "neg");
        break;
    }
    case ZI_CALL: {
        if (i->callee) {
            /* platform module constants are emitted at compile time so they
             * reflect the TARGET, not the host */
            if (!i->callee->zfunc && i->callee->symbol) {
                if (!strcmp(i->callee->symbol, "zag_platform_os")) {
                    i->result->lowered = (void *)make_str_const(bk, triple_os(bk->opts->triple), strlen(triple_os(bk->opts->triple)));
                    break;
                }
                if (!strcmp(i->callee->symbol, "zag_platform_arch")) {
                    const char *a = triple_arch(bk->opts->triple);
                    i->result->lowered = (void *)make_str_const(bk, a, strlen(a));
                    break;
                }
            }
            LLVMValueRef fn;
            if (i->callee->zfunc) {
                fn = (LLVMValueRef)i->callee->zfunc->lowered_fn;
            } else {
                fn = ensure_extern_fn(bk, i->callee);
            }
            if (!fn) break;
            FnDecl *fd = i->callee;
            bool has_result = i->result && i->result->ty && !type_is_void(i->result->ty);
            unsigned n = (unsigned)i->args.count;
            if (fd->zfunc) {
                Type **ptys = (Type **)arena_alloc(bk->arena, (fd->nparams ? fd->nparams : 1) * sizeof(Type *));
                for (size_t k = 0; k < fd->nparams; k++) ptys[k] = fd->params[k]->ty;
                LLVMTypeRef fnty = fn_type_for(bk, ptys, fd->nparams, fd->ret);
                LLVMValueRef *args = (LLVMValueRef *)arena_alloc(bk->arena, (n ? n : 1) * sizeof(LLVMValueRef));
                for (unsigned k = 0; k < n; k++) args[k] = vof((ZVal *)i->args.items[k]);
                if (has_result)
                    i->result->lowered = (void *)LLVMBuildCall2(bk->b, fnty, fn, args, n, "call");
                else
                    LLVMBuildCall2(bk->b, fnty, fn, args, n, "");
            } else {
                LLVMTypeRef fnty = extern_fn_type(bk, fd);
                bool ret_str = type_is_str(fd->ret);
                LLVMValueRef *args = (LLVMValueRef *)arena_alloc(bk->arena, (n * 2 + 1) * sizeof(LLVMValueRef));
                unsigned ai = 0;
                LLVMValueRef sret = NULL;
                if (ret_str) {
                    sret = LLVMBuildAlloca(bk->b, lower_type(bk, fd->ret), "sret");
                    args[ai++] = sret;
                }
                for (unsigned k = 0; k < n; k++) {
                    ZVal *av = (ZVal *)i->args.items[k];
                    LLVMValueRef aval = vof(av);
                    if (type_is_str(av->ty)) {
                        args[ai++] = str_ptr(bk, aval);
                        args[ai++] = str_len(bk, aval);
                    } else {
                        args[ai++] = aval;
                    }
                }
                if (ret_str) {
                    LLVMBuildCall2(bk->b, fnty, fn, args, ai, "");
                    i->result->lowered = (void *)LLVMBuildLoad2(bk->b, lower_type(bk, fd->ret), sret, "sret.load");
                } else if (has_result) {
                    i->result->lowered = (void *)LLVMBuildCall2(bk->b, fnty, fn, args, ai, "call");
                } else {
                    LLVMBuildCall2(bk->b, fnty, fn, args, ai, "");
                }
            }
        } else if (i->builtin) {
            LLVMValueRef r = lower_call_builtin(bk, i);
            if (i->result) i->result->lowered = (void *)r;
        }
        break;
    }
    case ZI_STRLEN:
        i->result->lowered = (void *)str_len(bk, vof(i->a));
        break;
    case ZI_CAST:
        i->result->lowered = (void *)lower_cast(bk, i);
        break;
    case ZI_FIELDADDR: {
        /* struct GEP: need the struct type of the base address */
        StructDecl *sd = i->a->ty->pointee ? i->a->ty->pointee->sdecl : NULL;
        LLVMTypeRef structty = lower_struct(bk, sd);
        i->result->lowered = (void *)LLVMBuildStructGEP2(bk->b, structty, vof(i->a), (unsigned)i->index, "fld");
        break;
    }
    case ZI_FIELDVAL:
        i->result->lowered = (void *)LLVMBuildExtractValue(bk->b, vof(i->a), (unsigned)i->index, "fld");
        break;
    case ZI_INDEXADDR: {
        i->result->lowered = (void *)lower_indexaddr(bk, i);
        break;
    }
    case ZI_SLICE:
        i->result->lowered = (void *)lower_slice(bk, i);
        break;
    case ZI_MAKEAGG: {
        LLVMTypeRef aggt = lower_type(bk, i->result->ty);
        LLVMValueRef agg = LLVMGetUndef(aggt);
        for (unsigned k = 0; k < i->vals.count; k++) {
            LLVMValueRef v = vof((ZVal *)i->vals.items[k]);
            if (!v) continue;
            agg = LLVMBuildInsertValue(bk->b, agg, v, k, "agg");
        }
        i->result->lowered = (void *)agg;
        break;
    }
    case ZI_BR: {
        LLVMValueRef c = bool_to_i1(bk, vof(i->a));
        LLVMBuildCondBr(bk->b, c, bk->bb_by_id[i->target->id], bk->bb_by_id[i->else_target->id]);
        break;
    }
    case ZI_JMP:
        LLVMBuildBr(bk->b, bk->bb_by_id[i->target->id]);
        break;
    case ZI_RET:
        if (i->a && vof(i->a)) LLVMBuildRet(bk->b, vof(i->a));
        else if (bk->cur_ret_void) LLVMBuildRetVoid(bk->b);
        /* A value-less return in a non-void function is the implicit exit of an
         * unreachable block (every reachable path returns, which semantic
         * analysis has already checked). `ret void` there would be invalid IR. */
        else LLVMBuildUnreachable(bk->b);
        break;
    case ZI_UNREACHABLE:
        LLVMBuildUnreachable(bk->b);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* function lowering                                                    */
/* ------------------------------------------------------------------ */

/* phase 1: create the LLVM function (so forward references work) */
static void declare_func(Bk *bk, ZFunc *f) {
    Type **ptys = (Type **)arena_alloc(bk->arena, (f->nparams ? f->nparams : 1) * sizeof(Type *));
    for (size_t i = 0; i < f->nparams; i++) ptys[i] = f->params[i]->ty;
    LLVMTypeRef fnty = fn_type_for(bk, ptys, f->nparams, f->ret);
    LLVMValueRef fn = LLVMAddFunction(bk->mod, f->symbol, fnty);
    f->lowered_fn = fn;
}

/* phase 2: lower the body */
static void lower_func(Bk *bk, ZFunc *f) {
    LLVMValueRef fn = (LLVMValueRef)f->lowered_fn;
    if (!fn) {
        declare_func(bk, f);
        fn = (LLVMValueRef)f->lowered_fn;
    }
    bk->cur_fn = fn;
    bk->cur_ret_void = (f->ret == NULL || f->ret->kind == TY_VOID);

    /* all blocks up front; entry first */
    size_t nblocks = f->blocks.count;
    bk->bbs_cap = nblocks + 16;
    bk->bb_by_id = (LLVMBasicBlockRef *)arena_calloc(bk->arena, bk->bbs_cap * sizeof(LLVMBasicBlockRef));
    for (size_t i = 0; i < nblocks; i++) {
        ZBlock *zb = (ZBlock *)f->blocks.items[i];
        LLVMBasicBlockRef bb = LLVMAppendBasicBlockInContext(bk->ctx, fn, zb->label);
        bk->bb_by_id[zb->id] = bb;
    }

    /* prologue: allocas for every local in the entry block */
    LLVMBasicBlockRef entry_bb = bk->bb_by_id[f->entry->id];
    LLVMPositionBuilderAtEnd(bk->b, entry_bb);

    size_t nslots = f->locals.count;
    bk->slots_cap = nslots + 16;
    bk->slot_by_id = (LLVMValueRef *)arena_calloc(bk->arena, bk->slots_cap * sizeof(LLVMValueRef));
    for (size_t i = 0; i < nslots; i++) {
        ZLocal *l = (ZLocal *)f->locals.items[i];
        LLVMValueRef alloca = LLVMBuildAlloca(bk->b, lower_type(bk, l->ty), l->name ? l->name : "tmp");
        l->lowered = (void *)alloca;
        bk->slot_by_id[l->id] = alloca;
        if (l->track_owned) {
            LLVMValueRef ob = LLVMBuildAlloca(bk->b, LLVMInt1TypeInContext(bk->ctx), "ownbit");
            LLVMBuildStore(bk->b, LLVMConstInt(LLVMInt1TypeInContext(bk->ctx), 0, 0), ob);
            l->lowered_owned = (void *)ob;
        }
    }

    /* store incoming parameter values into their slots */
    for (size_t i = 0; i < f->nparams; i++) {
        LLVMValueRef p = LLVMGetParam(fn, (unsigned)i);
        LLVMBuildStore(bk->b, p, slot_of(f->params[i]));
    }

    /* emit instructions block by block */
    for (size_t bi = 0; bi < nblocks; bi++) {
        ZBlock *zb = (ZBlock *)f->blocks.items[bi];
        LLVMPositionBuilderAtEnd(bk->b, bk->bb_by_id[zb->id]);
        for (size_t k = 0; k < zb->instrs.count; k++) {
            lower_instr(bk, (ZInstr *)zb->instrs.items[k]);
        }
    }

    /* verify */
    if (LLVMVerifyFunction(fn, LLVMReturnStatusAction)) {
        char fname[256];
        snprintf(fname, sizeof fname, "%s", f->name ? f->name : f->symbol);
        bk_diag(bk, "LLVM verification failed for function '%s'; the program is malformed", fname);
        if (getenv("ZAG_DEBUG_DUMP_IR")) {
            char *ir = LLVMPrintModuleToString(bk->mod);
            fprintf(stderr, "--- begin IR dump ---\n%s--- end IR dump ---\n", ir);
            LLVMDisposeMessage(ir);
        }
    }
}

/* ------------------------------------------------------------------ */
/* driver                                                               */
/* ------------------------------------------------------------------ */

static void init_targets(void) {
    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    LLVMInitializeAArch64AsmPrinter();
}

int backend_compile(Arena *arena, ZModule *zir, Diag *diag, const BackendOptions *opts) {
    if (zag_llvm_ensure() != 0) {
        diag_error(diag, loc_make(NULL, 0, 0), "%s", zag_llvm_error());
        return 1;
    }
    init_targets();

    Bk bk;
    memset(&bk, 0, sizeof bk);
    strmap_init(&bk.sd_cache, arena);
    strmap_init(&bk.ef_cache, arena);
    bk.arena = arena;
    bk.diag = diag;
    bk.opts = opts;

    bk.ctx = LLVMContextCreate();
    bk.mod = LLVMModuleCreateWithNameInContext(opts->module_name ? opts->module_name : "zag", bk.ctx);
    bk.b = LLVMCreateBuilderInContext(bk.ctx);

    /* triple + datalayout */
    LLVMSetTarget(bk.mod, opts->triple);
    LLVMTargetRef target = NULL;
    char *err = NULL;
    if (LLVMGetTargetFromTriple(opts->triple, &target, &err)) {
        bk_diag(&bk, "no LLVM target registered for triple '%s': %s", opts->triple, err ? err : "?");
        LLVMDisposeMessage(err);
        LLVMDisposeBuilder(bk.b);
        LLVMDisposeModule(bk.mod);
        LLVMContextDispose(bk.ctx);
        return 1;
    }
    LLVMCodeGenOptLevel cgl = opts->opt_level >= 2 ? LLVMCodeGenLevelAggressive
                          : opts->opt_level == 1 ? LLVMCodeGenLevelLess
                          : LLVMCodeGenLevelDefault;
    LLVMTargetMachineRef tm = LLVMCreateTargetMachine(target, opts->triple, "generic", "",
                                                      cgl, LLVMRelocPIC, LLVMCodeModelDefault);
    if (!tm) {
        bk_diag(&bk, "could not create a target machine for triple '%s'", opts->triple);
        LLVMDisposeBuilder(bk.b);
        LLVMDisposeModule(bk.mod);
        LLVMContextDispose(bk.ctx);
        return 1;
    }
    bk.dl = LLVMCreateTargetDataLayout(tm);
    LLVMSetModuleDataLayout(bk.mod, bk.dl);

    /* functions: declare all first (forward references), then lower bodies */
    for (size_t i = 0; i < zir->funcs.count; i++)
        declare_func(&bk, (ZFunc *)zir->funcs.items[i]);
    for (size_t i = 0; i < zir->funcs.count; i++)
        lower_func(&bk, (ZFunc *)zir->funcs.items[i]);

    /* module-level verification */
    if (!diag_has_errors(diag)) {
        char *verr = NULL;
        if (LLVMVerifyModule(bk.mod, LLVMReturnStatusAction, &verr)) {
            bk_diag(&bk, "LLVM module verification failed: %s", verr ? verr : "?");
            LLVMDisposeMessage(verr);
        } else if (verr) {
            LLVMDisposeMessage(verr);
        }
    }

    /* optimization pipeline */
    if (!diag_has_errors(diag)) {
        double t_opt = zag_perf_now_ms();
        if (optimizer_run(bk.mod, tm, opts->opt_level, bk.diag) != 0) {
            /* errors reported through diag */
        }
        zag_perf_add(ZP_LLVM_OPT, zag_perf_now_ms() - t_opt);
    }

    /* optional IR dump (after optimization, so -O levels are visible) */
    if (opts->out_ir && !diag_has_errors(diag)) {
        char *ir = LLVMPrintModuleToString(bk.mod);
        write_entire_file(opts->out_ir, ir, strlen(ir));
        LLVMDisposeMessage(ir);
    }

    int rc = 1;
    if (!diag_has_errors(diag)) {
        err = NULL;
        double t_emit = zag_perf_now_ms();
        if (LLVMTargetMachineEmitToFile(tm, bk.mod, opts->out_obj, LLVMObjectFile, &err)) {
            bk_diag(&bk, "object file emission failed: %s", err ? err : "?");
            LLVMDisposeMessage(err);
        } else {
            rc = 0;
        }
        zag_perf_add(ZP_LLVM_EMIT, zag_perf_now_ms() - t_emit);
    }

    /* the datalayout was created with LLVMCreateTargetDataLayout (a copy the
     * module keeps its own version of); release it */
    if (bk.dl) LLVMDisposeTargetData((LLVMTargetDataRef)bk.dl);
    LLVMDisposeTargetMachine(tm);
    LLVMDisposeBuilder(bk.b);
    LLVMDisposeModule(bk.mod);
    LLVMContextDispose(bk.ctx);
    return rc;
}
