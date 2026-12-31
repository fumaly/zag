/* zir.c - AST -> ZIR lowering.
 *
 * Lowering strategy:
 *  - expressions produce ZVal* results;
 *  - loads/stores/addr-of go through address values (LOCALADDR / FIELDADDR /
 *    INDEXADDR / pointer values from DEREF);
 *  - rvalue aggregates that need an address are spilled to hidden locals;
 *  - control flow becomes basic blocks; short-circuit logic and loops use
 *    dedicated blocks;
 *  - `defer` actions are materialized at every scope exit (fallthrough,
 *    return, break, continue), innermost-first.
 */
#include "zir.h"

typedef struct {
    Stmt *stmt;
    int scope_id;
} DeferEntry;

typedef struct {
    ZBlock *break_target;
    ZBlock *continue_target;
    size_t defer_base;      /* index into the defer stack to unwind to */
} LoopCtx;

typedef struct {
    Arena *arena;
    Diag *diag;
    ZFunc *fn;
    ZBlock *cur;
    int block_seq, val_seq, local_seq, scope_seq;
    PtrList blocks;
    PtrList locals;
    DeferEntry defers[256];
    size_t ndefers;
    LoopCtx loops[64];
    size_t nloops;
    int cur_scope_id;
} ZGen;

/* ------------------------------------------------------------------ */
/* helpers                                                              */
/* ------------------------------------------------------------------ */

static ZBlock *block_new(ZGen *g, const char *hint) {
    ZBlock *b = (ZBlock *)arena_calloc(g->arena, sizeof(ZBlock));
    b->id = g->block_seq++;
    if (hint) snprintf(b->label, sizeof b->label, "%s%d", hint, b->id);
    else snprintf(b->label, sizeof b->label, "b%d", b->id);
    ptrlist_init(&b->instrs, g->arena);
    ptrlist_push(&g->blocks, b);
    return b;
}

static ZInstr *instr_new(ZGen *g, ZOp op, Loc loc) {
    ZInstr *i = (ZInstr *)arena_calloc(g->arena, sizeof(ZInstr));
    i->op = op;
    i->loc = loc;
    i->file = loc.file ? arena_strdup(g->arena, loc.file) : NULL;
    i->line = loc.line;
    ptrlist_push(&g->cur->instrs, i);
    return i;
}

static ZVal *val_new(ZGen *g, Type *ty, ZInstr *def) {
    ZVal *v = (ZVal *)arena_calloc(g->arena, sizeof(ZVal));
    v->ty = ty;
    v->id = g->val_seq++;
    v->def = def;
    return v;
}

static ZLocal *local_new(ZGen *g, const char *name, Type *ty, bool is_param) {
    ZLocal *l = (ZLocal *)arena_calloc(g->arena, sizeof(ZLocal));
    l->name = name;
    l->ty = ty;
    l->id = g->local_seq++;
    l->is_param = is_param;
    ptrlist_push(&g->locals, l);
    return l;
}

static void emit_own_set(ZGen *g, ZLocal *l, bool v, Loc loc);

static ZVal *emit_v(ZGen *g, ZOp op, Type *ty, Loc loc) {
    ZInstr *i = instr_new(g, op, loc);
    i->ty = ty;
    i->result = val_new(g, ty, i);
    return i->result;
}

/* ------------------------------------------------------------------ */
/* defer machinery                                                      */
/* ------------------------------------------------------------------ */

static void gen_stmt(ZGen *g, Stmt *st);

static void defer_push(ZGen *g, Stmt *st, int scope_id) {
    if (g->ndefers >= sizeof g->defers / sizeof g->defers[0]) return;
    g->defers[g->ndefers].stmt = st;
    g->defers[g->ndefers].scope_id = scope_id;
    g->ndefers++;
}

/* emit deferred statements from index `from` (innermost first) WITHOUT
 * popping them: every exit path (scope end, return, break, continue) needs
 * its own copy of the deferred code */
static void defer_emit_from(ZGen *g, size_t from) {
    for (size_t k = g->ndefers; k > from; k--) {
        DeferEntry *e = &g->defers[k - 1];
        if (g->cur->terminated) {
            ZBlock *nb = block_new(g, "defer");
            g->cur = nb;
        }
        gen_stmt(g, e->stmt);
    }
}

/* scope exit: emit the pending defers of this scope, then drop them */
static void defer_scope_exit(ZGen *g, size_t saved) {
    defer_emit_from(g, saved);
    g->ndefers = saved;
}

/* ------------------------------------------------------------------ */
/* expressions                                                           */
/* ------------------------------------------------------------------ */

static ZVal *gen_expr(ZGen *g, Expr *e);
static ZVal *gen_lvalue_addr(ZGen *g, Expr *e);

static ZVal *gen_load_addr(ZGen *g, ZVal *addr, Type *loadty, Loc loc) {
    ZVal *v = emit_v(g, ZI_LOAD, loadty, loc);
    v->def->a = addr;
    return v;
}

static void gen_store_addr(ZGen *g, ZVal *addr, ZVal *val, Loc loc) {
    ZInstr *i = instr_new(g, ZI_STORE, loc);
    i->a = addr;
    i->b = val;
    i->ty = val ? val->ty : NULL;
}

/* ensure an aggregate rvalue is materialized in a hidden local; returns its address */
static ZVal *spill_aggregate(ZGen *g, Expr *e, ZVal *aggval, Type *ty) {
    ZLocal *l = local_new(g, NULL, ty, false);
    l->name = arena_sprintf(g->arena, ".spill%d", l->id);
    ZVal *addr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, ty, false), e->loc);
    addr->def->local = l;
    if (aggval) gen_store_addr(g, addr, aggval, e->loc);
    return addr;
}

/* short-circuit && and || lowered with blocks and a hidden bool slot */
static ZVal *gen_shortcircuit(ZGen *g, Expr *e) {
    ZLocal *r = local_new(g, NULL, ty_bool(), false);
    r->name = arena_sprintf(g->arena, ".sc%d", r->id);
    ZVal *raddr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, ty_bool(), false), e->loc);
    raddr->def->local = r;

    ZVal *av = gen_expr(g, e->u.binary.l);
    if (!av) return NULL;
    gen_store_addr(g, raddr, av, e->loc);

    ZBlock *eval_b = block_new(g, e->u.binary.op == BIN_AND ? "and.rhs" : "or.rhs");
    ZBlock *join_b = block_new(g, "logic.join");

    ZInstr *br = instr_new(g, ZI_BR, e->loc);
    br->a = av;
    if (e->u.binary.op == BIN_AND) {
        br->target = eval_b;       /* &&: evaluate rhs only when lhs is true */
        br->else_target = join_b;
    } else {
        br->target = join_b;       /* ||: rhs only when lhs is false */
        br->else_target = eval_b;
    }
    g->cur->terminated = true;

    g->cur = eval_b;
    ZVal *bv = gen_expr(g, e->u.binary.r);
    if (bv) gen_store_addr(g, raddr, bv, e->loc);
    if (!g->cur->terminated) {
        instr_new(g, ZI_JMP, e->loc)->target = join_b;
        g->cur->terminated = true;
    }

    g->cur = join_b;
    return gen_load_addr(g, raddr, ty_bool(), e->loc);
}

static ZVal *gen_binop(ZGen *g, Expr *e) {
    BinOp op = e->u.binary.op;
    Type *ty = e->type;
    if (op == BIN_AND || op == BIN_OR)
        return gen_shortcircuit(g, e);
    ZVal *l = gen_expr(g, e->u.binary.l);
    ZVal *r = gen_expr(g, e->u.binary.r);
    if (!l || !r) return NULL;

    bool is_cmp = (op == BIN_EQ || op == BIN_NE || op == BIN_LT || op == BIN_GT ||
                   op == BIN_LE || op == BIN_GE);
    if (is_cmp) {
        ZVal *v = emit_v(g, ZI_CMP, ty_bool(), e->loc);
        v->def->binop = op;
        v->def->ty = e->u.binary.l->type;   /* operand type */
        v->def->a = l;
        v->def->b = r;
        return v;
    }

    ZVal *v = emit_v(g, ZI_BINOP, ty, e->loc);
    v->def->binop = op;
    v->def->a = l;
    v->def->b = r;
    if (e->append_owned && e->u.binary.l->kind == EX_IDENT && e->u.binary.l->s.sym) {
        v->def->append_owned = true;
        v->def->owned_local = e->u.binary.l->s.sym->zlocal;
        if (v->def->owned_local) v->def->owned_local->track_owned = true;
    }
    /* str concatenation is a BINOP on str; the backend lowers it to a
     * runtime call (zag_str_concat) */
    return v;
}

static ZVal *gen_call(ZGen *g, Expr *e) {
    Type *retty = e->type;

    /* arguments must be generated BEFORE the call instruction so their
     * defining instructions precede the use */
    PtrList argvals; ptrlist_init(&argvals, g->arena);
    for (size_t i = 0; i < e->u.call.nargs; i++) {
        Expr *a = e->u.call.args[i];
        if (!a) continue;     /* alloc's type argument is NULLed out by semantic */
        ZVal *av = gen_expr(g, a);
        if (av) ptrlist_push(&argvals, av);
    }

    if (e->builtin == BI_LEN) {
        ZVal *av0 = (argvals.count >= 1) ? (ZVal *)argvals.items[0] : NULL;
        if (av0 && av0->ty && type_is_array(av0->ty)) {
            /* fixed arrays know their length at compile time */
            ZVal *c = emit_v(g, ZI_CONST, ty_usize(), e->loc);
            c->def->lit.kind = ZLIT_INT;
            c->def->lit.ival = av0->ty->arr_len;
            return c;
        }
        ZVal *v = emit_v(g, ZI_STRLEN, ty_usize(), e->loc);
        v->def->a = (argvals.count >= 1) ? (ZVal *)argvals.items[0] : NULL;
        return v;
    }

    ZVal *v = emit_v(g, ZI_CALL, type_is_void(retty) ? NULL : retty, e->loc);
    if (e->builtin) {
        v->def->builtin = e->builtin;
        if (e->builtin == BI_FREE && e->u.call.nargs == 1 &&
            e->u.call.args[0] && e->u.call.args[0]->kind == EX_IDENT &&
            e->u.call.args[0]->s.sym && e->u.call.args[0]->s.sym->zlocal) {
            ZLocal *l = e->u.call.args[0]->s.sym->zlocal;
            if (type_is_str(l->ty)) emit_own_set(g, l, false, e->loc);
        }
        v->def->alloc_elem = e->s.elemtype;
    } else {
        v->def->callee = e->s.fn;
    }
    v->def->args = argvals;
    return v;
}

static int struct_field_index(StructDecl *sd, const char *name) {
    for (int i = 0; i < (int)sd->nfields; i++)
        if (!strcmp(sd->fields[i]->name, name)) return i;
    return -1;
}

/* shared: address of the i-th element of an EX_INDEX expression (bounds-checked) */
static ZVal *gen_index_addr(ZGen *g, Expr *e) {
    Expr *base = e->u.index.base;
    ZVal *baseaddr;
    if (type_is_ptr(base->type)) {
        /* indexing through a raw pointer: the pointer is the address */
        baseaddr = gen_expr(g, base);
    } else if (base->is_lvalue) {
        baseaddr = gen_lvalue_addr(g, base);
    } else {
        ZVal *bv = gen_expr(g, base);
        if (!bv) return NULL;
        baseaddr = spill_aggregate(g, base, bv, base->type);
    }
    if (!baseaddr) return NULL;
    ZVal *idx = gen_expr(g, e->u.index.index);
    if (!idx) return NULL;
    ZVal *ia = emit_v(g, ZI_INDEXADDR, ty_ptr(g->arena, e->type, e->is_mut_lvalue), e->loc);
    ia->def->a = baseaddr;
    ia->def->b = idx;
    ia->def->arr_len = type_is_array(base->type) ? base->type->arr_len : 0;
    ia->def->file = arena_strdup(g->arena, e->loc.file ? e->loc.file : "?");
    ia->def->line = e->loc.line;
    return ia;
}

static ZVal *gen_expr(ZGen *g, Expr *e) {
    if (!e) return NULL;
    switch (e->kind) {
    case EX_INT: {
        ZVal *v = emit_v(g, ZI_CONST, e->type, e->loc);
        v->def->lit.kind = ZLIT_INT;
        v->def->lit.ival = e->u.intlit.ival;
        v->def->lit.bneg = e->u.intlit.neg;
        return v;
    }
    case EX_FLOAT: {
        ZVal *v = emit_v(g, ZI_CONST, e->type, e->loc);
        v->def->lit.kind = ZLIT_FLOAT;
        v->def->lit.fval = e->u.floatlit.fval;
        return v;
    }
    case EX_BOOL: {
        ZVal *v = emit_v(g, ZI_CONST, ty_bool(), e->loc);
        v->def->lit.kind = ZLIT_BOOL;
        v->def->lit.ival = e->u.boollit.bval ? 1 : 0;
        return v;
    }
    case EX_STRING: {
        ZVal *v = emit_v(g, ZI_CONST, ty_str(), e->loc);
        v->def->lit.kind = ZLIT_STR;
        v->def->lit.bytes = e->u.strlit.str;
        v->def->lit.bytes_len = e->u.strlit.len;
        return v;
    }
    case EX_IDENT: {
        ZLocal *l = e->s.sym ? e->s.sym->zlocal : NULL;
        if (!l) return NULL;
        ZVal *addr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, l->ty, e->is_mut_lvalue), e->loc);
        addr->def->local = l;
        return gen_load_addr(g, addr, l->ty, e->loc);
    }
    case EX_BINARY: return gen_binop(g, e);
    case EX_UNARY: {
        ZVal *a = gen_expr(g, e->u.unary.e);
        if (e->u.unary.op == UN_NOT) {
            ZVal *v = emit_v(g, ZI_NOT, ty_bool(), e->loc);
            v->def->a = a;
            return v;
        }
        if (e->u.unary.op == UN_BITNOT) {
            ZVal *v = emit_v(g, ZI_BITNOT, e->type, e->loc);
            v->def->a = a;
            return v;
        }
        ZVal *v = emit_v(g, ZI_NEG, e->type, e->loc);
        v->def->a = a;
        return v;
    }
    case EX_CALL: return gen_call(g, e);
    case EX_INDEX: {
        ZVal *addr = gen_index_addr(g, e);
        if (!addr) return NULL;
        return gen_load_addr(g, addr, e->type, e->loc);
    }
    case EX_SLICE: {
        ZVal *base = gen_expr(g, e->u.slice.base);
        ZVal *lo = gen_expr(g, e->u.slice.lo);
        ZVal *hi = gen_expr(g, e->u.slice.hi);
        if (!base || !lo || !hi) return NULL;
        ZVal *v = emit_v(g, ZI_SLICE, ty_str(), e->loc);
        v->def->a = base;
        v->def->b = lo;
        v->def->c = hi;
        v->def->file = arena_strdup(g->arena, e->loc.file ? e->loc.file : "?");
        v->def->line = e->loc.line;
        return v;
    }
    case EX_FIELD: {
        if (e->u.field.base->is_lvalue) {
            ZVal *addr = gen_lvalue_addr(g, e);
            if (!addr) return NULL;
            return gen_load_addr(g, addr, e->type, e->loc);
        }
        /* rvalue struct: extract the field */
        ZVal *base = gen_expr(g, e->u.field.base);
        if (!base) return NULL;
        ZVal *v = emit_v(g, ZI_FIELDVAL, e->type, e->loc);
        v->def->a = base;
        v->def->index = struct_field_index(e->u.field.base->type->sdecl, e->u.field.name);
        return v;
    }
    case EX_STRUCT_LIT: {
        StructDecl *sd = e->s.sdecl;
        /* field values are generated BEFORE the MAKEAGG instruction so the
         * operands precede their use */
        ZVal **fieldvals = (ZVal **)arena_calloc(g->arena, sd->nfields * sizeof(ZVal *));
        for (size_t i = 0; i < e->u.structlit.nfields; i++) {
            FieldInit *fi = e->u.structlit.fields[i];
            ZVal *fv = gen_expr(g, fi->val);
            int idx = struct_field_index(sd, fi->name);
            if (idx >= 0) fieldvals[idx] = fv;
        }
        ZVal *agg = emit_v(g, ZI_MAKEAGG, e->type, e->loc);
        ptrlist_init(&agg->def->vals, g->arena);
        for (size_t j = 0; j < sd->nfields; j++)
            ptrlist_push(&agg->def->vals, fieldvals[j] ? fieldvals[j] : (void *)0);
        return agg;
    }
    case EX_ARR_LIT: {
        if (e->repeat) {
            /* repeat literal: one value, repeated N times */
            ZVal *ev = gen_expr(g, e->u.arrlit.elems[0]);
            ZVal *agg = emit_v(g, ZI_MAKEAGG, e->type, e->loc);
            ptrlist_init(&agg->def->vals, g->arena);
            for (size_t i = 0; i < e->u.arrlit.nelems; i++)
                ptrlist_push(&agg->def->vals, ev);
            return agg;
        }
        /* elements first, then the aggregate */
        PtrList elems; ptrlist_init(&elems, g->arena);
        for (size_t i = 0; i < e->u.arrlit.nelems; i++) {
            ZVal *ev = gen_expr(g, e->u.arrlit.elems[i]);
            ptrlist_push(&elems, ev);
        }
        ZVal *agg = emit_v(g, ZI_MAKEAGG, e->type, e->loc);
        ptrlist_init(&agg->def->vals, g->arena);
        for (size_t i = 0; i < elems.count; i++)
            ptrlist_push(&agg->def->vals, elems.items[i]);
        return agg;
    }
    case EX_CAST: {
        ZVal *a = gen_expr(g, e->u.cast.e);
        ZVal *v = emit_v(g, ZI_CAST, e->type, e->loc);
        v->def->a = a;
        v->def->from = e->u.cast.e->type;
        return v;
    }
    case EX_ADDR: {
        return gen_lvalue_addr(g, e->u.addr.e);
    }
    case EX_DEREF: {
        ZVal *p = gen_expr(g, e->u.deref);
        if (!p) return NULL;
        return gen_load_addr(g, p, e->type, e->loc);
    }
    case EX_RANGE:
    case EX_ASSIGN:
        return NULL;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* lvalue addresses                                                     */
/* ------------------------------------------------------------------ */

static ZVal *gen_lvalue_addr(ZGen *g, Expr *e) {
    if (!e) return NULL;
    switch (e->kind) {
    case EX_IDENT: {
        ZLocal *l = e->s.sym ? e->s.sym->zlocal : NULL;
        if (!l) return NULL;
        ZVal *addr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, l->ty, e->is_mut_lvalue), e->loc);
        addr->def->local = l;
        return addr;
    }
    case EX_FIELD: {
        ZVal *baseaddr;
        if (e->u.field.base->is_lvalue) {
            baseaddr = gen_lvalue_addr(g, e->u.field.base);
        } else {
            ZVal *base = gen_expr(g, e->u.field.base);
            if (!base) return NULL;
            baseaddr = spill_aggregate(g, e->u.field.base, base, e->u.field.base->type);
        }
        if (!baseaddr) return NULL;
        ZVal *fa = emit_v(g, ZI_FIELDADDR, ty_ptr(g->arena, e->type, e->is_mut_lvalue), e->loc);
        fa->def->a = baseaddr;
        fa->def->index = struct_field_index(e->u.field.base->type->sdecl, e->u.field.name);
        return fa;
    }
    case EX_INDEX:
        return gen_index_addr(g, e);
    case EX_DEREF:
        /* the pointer value itself is the address */
        return gen_expr(g, e->u.deref);
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* statements                                                           */
/* ------------------------------------------------------------------ */

static void gen_ret(ZGen *g, Expr *value, Loc loc) {
    if (g->cur->terminated) return;
    /* evaluate the return value BEFORE running defers */
    ZVal *v = value ? gen_expr(g, value) : NULL;
    defer_emit_from(g, 0);
    if (g->cur->terminated) return;
    ZInstr *i = instr_new(g, ZI_RET, loc);
    i->a = v;
    g->cur->terminated = true;
}

static void gen_block(ZGen *g, Stmt *blk, bool new_scope) {
    int saved_scope = g->cur_scope_id;
    size_t saved_defers = g->ndefers;
    if (new_scope) g->cur_scope_id = ++g->scope_seq;
    for (size_t i = 0; i < blk->u.block.n; i++)
        gen_stmt(g, blk->u.block.stmts[i]);
    if (new_scope) {
        if (!g->cur->terminated) {
            defer_scope_exit(g, saved_defers);
        } else {
            /* the block ended via return/break/continue, which already
             * emitted this scope's defers on its own path */
            g->ndefers = saved_defers;
        }
        g->cur_scope_id = saved_scope;
    }
}

static void gen_if(ZGen *g, Stmt *st) {
    ZVal *cond = gen_expr(g, st->u.ifs.cond);
    ZBlock *thenb = block_new(g, "if.then");
    ZBlock *elseb = block_new(g, st->u.ifs.elseb ? "if.else" : "if.end");
    ZBlock *endifb = block_new(g, "if.next");
    ZInstr *br = instr_new(g, ZI_BR, st->loc);
    br->a = cond;
    br->target = thenb;
    br->else_target = elseb;
    g->cur->terminated = true;

    g->cur = thenb;
    gen_block(g, st->u.ifs.thenb, true);
    if (!g->cur->terminated) {
        instr_new(g, ZI_JMP, st->loc)->target = endifb;
        g->cur->terminated = true;
    }

    if (st->u.ifs.elseb) {
        g->cur = elseb;
        if (st->u.ifs.elseb->kind == ST_BLOCK) {
            gen_block(g, st->u.ifs.elseb, true);
        } else {
            gen_stmt(g, st->u.ifs.elseb);   /* else-if chain */
        }
        if (!g->cur->terminated) {
            instr_new(g, ZI_JMP, st->loc)->target = endifb;
            g->cur->terminated = true;
        }
    } else {
        /* no else: the else branch of the BR flows to endifb */
        (void)elseb;
        /* the BR's else_target was set to elseb (labelled if.end); make that
         * block the same as endifb by simply not generating anything in it */
    }
    /* if there was no else, the 'elseb' block must jump to endifb */
    if (!st->u.ifs.elseb) {
        g->cur = elseb;
        instr_new(g, ZI_JMP, st->loc)->target = endifb;
        g->cur->terminated = true;
    }
    g->cur = endifb;
}

static void gen_while(ZGen *g, Stmt *st) {
    ZBlock *cond_b = block_new(g, "while.cond");
    ZBlock *body_b = block_new(g, "while.body");
    ZBlock *exit_b = block_new(g, "while.exit");

    if (!g->cur->terminated) {
        instr_new(g, ZI_JMP, st->loc)->target = cond_b;
        g->cur->terminated = true;
    }

    LoopCtx lc;
    lc.break_target = exit_b;
    lc.continue_target = cond_b;
    lc.defer_base = g->ndefers;
    g->loops[g->nloops++] = lc;

    g->cur = cond_b;
    ZVal *cond = gen_expr(g, st->u.whiles.cond);
    ZInstr *br = instr_new(g, ZI_BR, st->loc);
    br->a = cond;
    br->target = body_b;
    br->else_target = exit_b;
    g->cur->terminated = true;

    g->cur = body_b;
    gen_block(g, st->u.whiles.body, true);
    if (!g->cur->terminated) {
        instr_new(g, ZI_JMP, st->loc)->target = cond_b;
        g->cur->terminated = true;
    }

    g->nloops--;
    g->cur = exit_b;
}

static void gen_for(ZGen *g, Stmt *st) {
    /* evaluate bounds once */
    ZVal *lo = gen_expr(g, st->u.fors.lo);
    ZVal *hi = gen_expr(g, st->u.fors.hi);
    if (!lo || !hi) return;
    Type *ity = st->u.fors.lo->type;

    ZLocal *ivar = local_new(g, st->u.fors.varname, ity, false);
    if (st->u.fors.sym) st->u.fors.sym->zlocal = ivar;

    ZVal *addr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, ity, false), st->loc);
    addr->def->local = ivar;
    gen_store_addr(g, addr, lo, st->loc);

    ZBlock *cond_b = block_new(g, "for.cond");
    ZBlock *body_b = block_new(g, "for.body");
    ZBlock *step_b = block_new(g, "for.step");
    ZBlock *exit_b = block_new(g, "for.exit");

    if (!g->cur->terminated) {
        instr_new(g, ZI_JMP, st->loc)->target = cond_b;
        g->cur->terminated = true;
    }

    LoopCtx lc;
    lc.break_target = exit_b;
    lc.continue_target = step_b;
    lc.defer_base = g->ndefers;
    g->loops[g->nloops++] = lc;

    /* cond block: i < hi ? */
    g->cur = cond_b;
    ZVal *iaddr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, ity, false), st->loc);
    iaddr->def->local = ivar;
    ZVal *iv = gen_load_addr(g, iaddr, ity, st->loc);
    ZVal *cmpv = emit_v(g, ZI_CMP, ty_bool(), st->loc);
    cmpv->def->binop = BIN_LT;
    cmpv->def->ty = ity;
    cmpv->def->a = iv;
    cmpv->def->b = hi;
    ZInstr *br = instr_new(g, ZI_BR, st->loc);
    br->a = cmpv;
    br->target = body_b;
    br->else_target = exit_b;
    g->cur->terminated = true;

    /* body */
    g->cur = body_b;
    gen_block(g, st->u.fors.body, true);
    if (!g->cur->terminated) {
        instr_new(g, ZI_JMP, st->loc)->target = step_b;
        g->cur->terminated = true;
    }

    /* step: i = i + 1 */
    g->cur = step_b;
    ZVal *iaddr2 = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, ity, false), st->loc);
    iaddr2->def->local = ivar;
    ZVal *iv2 = gen_load_addr(g, iaddr2, ity, st->loc);
    ZVal *one = emit_v(g, ZI_CONST, ity, st->loc);
    one->def->lit.kind = ZLIT_INT;
    one->def->lit.ival = 1;
    one->def->lit.bneg = false;
    ZVal *inc = emit_v(g, ZI_BINOP, ity, st->loc);
    inc->def->binop = BIN_ADD;
    inc->def->a = iv2;
    inc->def->b = one;
    gen_store_addr(g, iaddr2, inc, st->loc);
    instr_new(g, ZI_JMP, st->loc)->target = cond_b;
    g->cur->terminated = true;

    g->nloops--;
    g->cur = exit_b;
}

static void gen_break(ZGen *g, Stmt *st) {
    if (g->nloops == 0) return;
    LoopCtx *lc = &g->loops[g->nloops - 1];
    defer_emit_from(g, lc->defer_base);
    if (g->cur->terminated) return;
    instr_new(g, ZI_JMP, st->loc)->target = lc->break_target;
    g->cur->terminated = true;
}

static void gen_continue(ZGen *g, Stmt *st) {
    if (g->nloops == 0) return;
    LoopCtx *lc = &g->loops[g->nloops - 1];
    defer_emit_from(g, lc->defer_base);
    if (g->cur->terminated) return;
    instr_new(g, ZI_JMP, st->loc)->target = lc->continue_target;
    g->cur->terminated = true;
}

static void gen_assign(ZGen *g, Stmt *st) {
    ZVal *addr = gen_lvalue_addr(g, st->u.assign.target);
    ZVal *val = gen_expr(g, st->u.assign.value);
    if (addr && val)
        gen_store_addr(g, addr, val, st->loc);
    if (st->u.assign.target->kind == EX_IDENT && st->u.assign.target->s.sym) {
        ZLocal *l = st->u.assign.target->s.sym->zlocal;
        if (l && type_is_str(l->ty)) {
            if (val && val->def && val->def->append_owned) l->track_owned = true;
            emit_own_set(g, l, st->u.assign.value->owns_value, st->loc);
        }
    }
}

static void gen_compound(ZGen *g, Stmt *st) {
    ZVal *addr = gen_lvalue_addr(g, st->u.compound.target);
    ZVal *cur = gen_load_addr(g, addr, st->u.compound.target->type, st->loc);
    ZVal *rhs = gen_expr(g, st->u.compound.value);
    if (!addr || !cur || !rhs) return;
    if (type_is_str(st->u.compound.target->type)) {
        /* s += t  ==>  s = s + t */
        ZInstr *concat = instr_new(g, ZI_BINOP, st->loc);
        concat->binop = BIN_ADD;
        concat->ty = ty_str();
        concat->a = cur;
        concat->b = rhs;
        concat->append_owned = st->u.compound.append_owned;
        if (concat->append_owned && st->u.compound.target->kind == EX_IDENT &&
            st->u.compound.target->s.sym) {
            concat->owned_local = st->u.compound.target->s.sym->zlocal;
            if (concat->owned_local) concat->owned_local->track_owned = true;
        }
        concat->result = val_new(g, ty_str(), concat);
        gen_store_addr(g, addr, concat->result, st->loc);
        if (st->u.compound.target->kind == EX_IDENT && st->u.compound.target->s.sym) {
            ZLocal *l = st->u.compound.target->s.sym->zlocal;
            if (l && type_is_str(l->ty)) {
                l->track_owned = true;
                emit_own_set(g, l, true, st->loc);
            }
        }
        return;
    }
    ZVal *res = emit_v(g, ZI_BINOP, st->u.compound.target->type, st->loc);
    res->def->binop = st->u.compound.op;
    res->def->a = cur;
    res->def->b = rhs;
    gen_store_addr(g, addr, res, st->loc);
}

static void emit_own_set(ZGen *g, ZLocal *l, bool v, Loc loc) {
    if (!l) return;
    ZInstr *i = instr_new(g, ZI_OWN_SET, loc);
    i->local = l;
    i->own_value = v;
}

static void gen_var(ZGen *g, Stmt *st) {
    Type *ty = st->u.var.ty ? st->u.var.ty : (st->u.var.init ? st->u.var.init->type : NULL);
    if (!ty) return;
    ZVal *init = st->u.var.init ? gen_expr(g, st->u.var.init) : NULL;
    ZLocal *l = local_new(g, st->u.var.name, ty, false);
    if (st->u.var.sym) st->u.var.sym->zlocal = l;
    ZVal *addr = emit_v(g, ZI_LOCALADDR, ty_ptr(g->arena, ty, st->u.var.is_mut), st->loc);
    addr->def->local = l;
    if (init) gen_store_addr(g, addr, init, st->loc);
    if (type_is_str(ty) && st->u.var.init && st->u.var.init->owns_value) {
        l->track_owned = true;
        emit_own_set(g, l, true, st->loc);
    }
}

static void gen_stmt(ZGen *g, Stmt *st) {
    if (!st) return;
    switch (st->kind) {
    case ST_VAR: gen_var(g, st); break;
    case ST_ASSIGN: gen_assign(g, st); break;
    case ST_COMPOUND: gen_compound(g, st); break;
    case ST_IF: gen_if(g, st); break;
    case ST_WHILE: gen_while(g, st); break;
    case ST_FOR: gen_for(g, st); break;
    case ST_RETURN: gen_ret(g, st->u.ret_expr, st->loc); break;
    case ST_BREAK: gen_break(g, st); break;
    case ST_CONTINUE: gen_continue(g, st); break;
    case ST_DEFER:
        defer_push(g, st->u.defer_stmt, g->cur_scope_id);
        break;
    case ST_UNSAFE:
        gen_block(g, st->u.unsafe_block, true);
        break;
    case ST_BLOCK:
        gen_block(g, st, true);
        break;
    case ST_EXPR:
        gen_expr(g, st->u.expr);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* per-function generation                                             */
/* ------------------------------------------------------------------ */

static ZFunc *zir_gen_fn(Arena *arena, Diag *diag, FnDecl *fd) {
    (void)diag;
    ZGen g;
    memset(&g, 0, sizeof g);
    g.arena = arena;

    ZFunc *fn = (ZFunc *)arena_calloc(arena, sizeof(ZFunc));
    fd->zfunc = fn;
    fn->decl = fd;
    fn->name = fd->qualname;
    fn->symbol = fd->symbol;
    fn->ret = fd->ret;
    fn->is_entry = fd->is_entry;
    fn->nparams = fd->nparams;
    fn->params = (ZLocal **)arena_calloc(arena, sizeof(ZLocal *) * (fd->nparams ? fd->nparams : 1));

    ptrlist_init(&g.blocks, arena);
    ptrlist_init(&g.locals, arena);

    /* entry block */
    ZBlock *entry = block_new(&g, "entry");
    fn->entry = entry;
    g.cur = entry;

    /* parameter locals: bind each param's VarSym to its ZLocal slot */
    for (size_t i = 0; i < fd->nparams; i++) {
        Param *pm = fd->params[i];
        ZLocal *l = local_new(&g, pm->name, pm->ty, true);
        fn->params[i] = l;
        if (pm->sym) {
            pm->sym->zlocal = l;
            /* parameter value arrives through the LLVM argument; ZIR stores a
             * LOCALADDR for the entry block via the backend's prologue. */
        }
    }

    /* generate body */
    gen_block(&g, fd->body, true);

    /* implicit return */
    if (!g.cur->terminated) {
        instr_new(&g, ZI_RET, fd->loc);
        g.cur->terminated = true;
    }

    fn->locals = g.locals;
    fn->blocks = g.blocks;
    return fn;
}

/* ------------------------------------------------------------------ */
/* module generation                                                    */
/* ------------------------------------------------------------------ */

ZModule *zir_gen_module(Arena *arena, Program *prog, ModuleLoader *mods, Diag *diag) {
    (void)diag;
    ZModule *m = (ZModule *)arena_calloc(arena, sizeof(ZModule));
    m->arena = arena;
    ptrlist_init(&m->funcs, arena);

    PtrList all; ptrlist_init(&all, arena);

    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind == DECL_FN && d->u.fn->body && !d->u.fn->is_extern) {
            ptrlist_push(&all, d->u.fn);
        }
    }
    /* functions from imported local modules also have bodies */
    if (mods) {
        for (size_t i = 0; i < mods->nloaded; i++) {
            Module *mod = mods->loaded[i];
            for (size_t j = 0; j < mod->nfns; j++) {
                if (mod->fns[j]->body && !mod->fns[j]->is_extern)
                    ptrlist_push(&all, mod->fns[j]);
            }
        }
    }

    for (size_t i = 0; i < all.count; i++) {
        FnDecl *fd = list_at(FnDecl, &all, i);
        ZFunc *zf = zir_gen_fn(arena, diag, fd);
        ptrlist_push(&m->funcs, zf);
    }
    return m;
}

/* ------------------------------------------------------------------ */
/* textual dump                                                         */
/* ------------------------------------------------------------------ */

const char *zirop_name(ZOp op) {
    switch (op) {
    case ZI_CONST: return "const";
    case ZI_LOCALADDR: return "localaddr";
    case ZI_LOAD: return "load";
    case ZI_STORE: return "store";
    case ZI_BINOP: return "binop";
    case ZI_CMP: return "cmp";
    case ZI_NOT: return "not";
    case ZI_BITNOT: return "bitnot";
    case ZI_NEG: return "neg";
    case ZI_CALL: return "call";
    case ZI_CAST: return "cast";
    case ZI_FIELDADDR: return "fieldaddr";
    case ZI_FIELDVAL: return "fieldval";
    case ZI_INDEXADDR: return "indexaddr";
    case ZI_SLICE: return "slice";
    case ZI_STRLEN: return "strlen";
    case ZI_OWN_SET: return "ownset";
    case ZI_MAKEAGG: return "makeagg";
    case ZI_BR: return "br";
    case ZI_JMP: return "jmp";
    case ZI_RET: return "ret";
    case ZI_UNREACHABLE: return "unreachable";
    }
    return "?";
}

static void lit_print(StrBuf *sb, ZLit *l) {
    switch (l->kind) {
    case ZLIT_INT:
        if (l->bneg) sb_printf(sb, "-%llu", (unsigned long long)l->ival);
        else sb_printf(sb, "%llu", (unsigned long long)l->ival);
        break;
    case ZLIT_FLOAT: sb_printf(sb, "%g", l->fval); break;
    case ZLIT_BOOL: sb_puts(sb, l->ival ? "true" : "false"); break;
    case ZLIT_STR: {
        sb_puts(sb, "\"");
        for (size_t i = 0; i < l->bytes_len; i++) {
            char c = l->bytes[i];
            if (c == '\n') sb_puts(sb, "\\n");
            else if (c == '\t') sb_puts(sb, "\\t");
            else if (c == '\r') sb_puts(sb, "\\r");
            else if (c == '"') sb_puts(sb, "\\\"");
            else if (c == '\\') sb_puts(sb, "\\\\");
            else sb_putc(sb, c);
        }
        sb_puts(sb, "\"");
        break;
    }
    }
}

static void val_ref(StrBuf *sb, ZVal *v) {
    if (!v) { sb_puts(sb, "_"); return; }
    sb_printf(sb, "v%d", v->id);
}

static void instr_print(StrBuf *sb, ZInstr *i) {
    if (i->result) {
        sb_printf(sb, "  v%d = %s", i->result->id, zirop_name(i->op));
    } else {
        sb_printf(sb, "  %s", zirop_name(i->op));
    }
    switch (i->op) {
    case ZI_CONST:
        sb_puts(sb, " ");
        lit_print(sb, &i->lit);
        break;
    case ZI_LOCALADDR:
        sb_printf(sb, " @%s", i->local ? i->local->name : "?");
        break;
    case ZI_LOAD: case ZI_NOT: case ZI_BITNOT: case ZI_NEG: case ZI_STRLEN: case ZI_FIELDVAL: case ZI_CAST:
        sb_puts(sb, " ");
        val_ref(sb, i->a);
        break;
    case ZI_STORE:
        sb_puts(sb, " ");
        val_ref(sb, i->a);
        sb_puts(sb, " <- ");
        val_ref(sb, i->b);
        break;
    case ZI_BINOP: case ZI_CMP:
        sb_printf(sb, "%s ", binop_name(i->binop));
        val_ref(sb, i->a);
        sb_puts(sb, ", ");
        val_ref(sb, i->b);
        break;
    case ZI_CALL: {
        if (i->callee) sb_printf(sb, " fn:%s", i->callee->qualname);
        else sb_printf(sb, " builtin:%d", i->builtin);
        for (size_t k = 0; k < i->args.count; k++) {
            sb_puts(sb, " ");
            val_ref(sb, (ZVal *)i->args.items[k]);
        }
        break;
    }
    case ZI_FIELDADDR:
        sb_printf(sb, " ");
        val_ref(sb, i->a);
        sb_printf(sb, ", f%d", i->index);
        break;
    case ZI_INDEXADDR:
        val_ref(sb, i->a);
        sb_printf(sb, "[");
        val_ref(sb, i->b);
        sb_printf(sb, "] len=%llu", (unsigned long long)i->arr_len);
        break;
    case ZI_SLICE:
        val_ref(sb, i->a);
        sb_puts(sb, "[");
        val_ref(sb, i->b);
        sb_puts(sb, "..");
        val_ref(sb, i->c);
        sb_puts(sb, "]");
        break;
    case ZI_MAKEAGG:
        for (size_t k = 0; k < i->vals.count; k++) {
            sb_puts(sb, " ");
            val_ref(sb, (ZVal *)i->vals.items[k]);
        }
        break;
    case ZI_BR:
        sb_puts(sb, " ");
        val_ref(sb, i->a);
        sb_printf(sb, " -> %s | %s", i->target ? i->target->label : "?",
                  i->else_target ? i->else_target->label : "?");
        break;
    case ZI_JMP:
        sb_printf(sb, " -> %s", i->target ? i->target->label : "?");
        break;
    case ZI_RET:
        sb_puts(sb, " ");
        val_ref(sb, i->a);
        break;
    case ZI_OWN_SET:
        sb_printf(sb, " @%s = %d", i->local ? i->local->name : "?", i->own_value ? 1 : 0);
        break;
    default: break;
    }
    sb_puts(sb, "\n");
}

char *zir_print_module(Arena *arena, ZModule *m) {
    StrBuf sb;
    sb_init(&sb, arena);
    sb_puts(&sb, "; ZIR dump (experimental format)\n");
    for (size_t fi = 0; fi < m->funcs.count; fi++) {
        ZFunc *f = (ZFunc *)m->funcs.items[fi];
        sb_printf(&sb, "\nfn %s : %s (", f->name, type_name(f->ret));
        for (size_t i = 0; i < f->nparams; i++)
            sb_printf(&sb, "%s%s: %s", i ? ", " : "", f->params[i]->name, type_name(f->params[i]->ty));
        sb_puts(&sb, ") {\n");
        for (size_t i = 0; i < f->locals.count; i++) {
            ZLocal *l = (ZLocal *)f->locals.items[i];
            sb_printf(&sb, "  @%d:%s: %s\n", l->id, l->name ? l->name : "(hidden)", type_name(l->ty));
        }
        for (size_t i = 0; i < f->blocks.count; i++) {
            ZBlock *b = (ZBlock *)f->blocks.items[i];
            sb_printf(&sb, "%s:\n", b->label);
            for (size_t j = 0; j < b->instrs.count; j++)
                instr_print(&sb, (ZInstr *)b->instrs.items[j]);
        }
        sb_puts(&sb, "}\n");
    }
    return arena_strdup(arena, sb_cstr(&sb));
}
