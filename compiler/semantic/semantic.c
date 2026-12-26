/* semantic.c - symbol tables, scopes, and type checking for Zag.
 *
 * The analysis runs in phases:
 *   1. collect declarations across the main file and every imported module:
 *      structs, functions (signatures), imports (with cycle detection);
 *   2. resolve all named types to struct declarations (and reject unknown
 *      types, struct self-containment, duplicate fields);
 *   3. check every function body: scopes, expressions, lvalues, statements,
 *      return-path completeness.
 */
#include "semantic.h"

/* ------------------------------------------------------------------ */
/* Scopes and variable symbols                                          */
/* ------------------------------------------------------------------ */

typedef struct Scope {
    PtrList vars;               /* VarSym* */
    struct Scope *parent;
} Scope;

static Scope *scope_push(Sem *s) {
    Scope *sc = (Scope *)arena_calloc(s->arena, sizeof(Scope));
    ptrlist_init(&sc->vars, s->arena);
    sc->parent = s->scope;
    s->scope = sc;
    return sc;
}

static Scope *scope_pop(Sem *s) {
    Scope *sc = s->scope;
    if (sc) s->scope = sc->parent;
    return sc;
}

static VarSym *scope_find_local(Scope *sc, const char *name) {
    while (sc) {
        list_for(VarSym, &sc->vars, it) {
            if (!strcmp((*it)->name, name)) return *it;
        }
        sc = sc->parent;
    }
    return NULL;
}

static VarSym *scope_declare(Sem *s, const char *name, Type *ty, bool is_mut, Loc loc, bool is_param) {
    /* duplicate declaration in the SAME scope */
    list_for(VarSym, &s->scope->vars, it) {
        if (!strcmp((*it)->name, name)) {
            diag_error(s->diag, loc, "duplicate declaration of '%s' in the same scope", name);
            diag_hint(s->diag, "first declared at %s:%d:%d",
                      (*it)->loc.file ? (*it)->loc.file : "?", (*it)->loc.line, (*it)->loc.col);
            return NULL;
        }
    }
    VarSym *v = (VarSym *)arena_calloc(s->arena, sizeof(VarSym));
    v->name = name;
    v->ty = ty;
    v->is_mut = is_mut;
    v->is_param = is_param;
    v->loc = loc;
    ptrlist_push(&s->scope->vars, v);
    return v;
}

/* ------------------------------------------------------------------ */
/* Global tables                                                        */
/* ------------------------------------------------------------------ */

FnDecl *sem_find_fn(Sem *s, const char *qualname) {
    for (size_t i = 0; i < s->nfns; i++)
        if (!strcmp(s->fns[i]->qualname, qualname)) return s->fns[i];
    return NULL;
}

StructDecl *sem_find_struct(Sem *s, const char *name) {
    for (size_t i = 0; i < s->nstructs; i++) {
        if (!strcmp(s->structs[i]->name, name)) return s->structs[i];
        if (s->structs[i]->qualname && !strcmp(s->structs[i]->qualname, name)) return s->structs[i];
    }
    return NULL;
}

static void register_fn(Sem *s, FnDecl *fd) {
    if (sem_find_fn(s, fd->qualname)) {
        FnDecl *other = sem_find_fn(s, fd->qualname);
        diag_error(s->diag, fd->loc, "duplicate function '%s'", fd->qualname);
        diag_hint(s->diag, "first declared at %s:%d:%d",
                  other->loc.file ? other->loc.file : "?", other->loc.line, other->loc.col);
        return;
    }
    s->fns = (FnDecl **)arena_resize(s->arena, s->fns, s->nfns * sizeof(FnDecl *),
                                     (s->nfns + 1) * sizeof(FnDecl *));
    s->fns[s->nfns++] = fd;
}

static void register_struct(Sem *s, StructDecl *sd) {
    if (sem_find_struct(s, sd->name)) {
        StructDecl *other = sem_find_struct(s, sd->name);
        diag_error(s->diag, sd->loc, "duplicate struct '%s'", sd->name);
        diag_hint(s->diag, "first declared at %s:%d:%d",
                  other->loc.file ? other->loc.file : "?", other->loc.line, other->loc.col);
        return;
    }
    if (sd->qualname && sem_find_struct(s, sd->qualname)) {
        diag_error(s->diag, sd->loc, "duplicate struct '%s'", sd->qualname);
        return;
    }
    s->structs = (StructDecl **)arena_resize(s->arena, s->structs, s->nstructs * sizeof(StructDecl *),
                                             (s->nstructs + 1) * sizeof(StructDecl *));
    s->structs[s->nstructs++] = sd;
}

static bool is_module_name(Sem *s, const char *name) {
    for (size_t i = 0; i < s->nmodules; i++)
        if (!strcmp(s->modules[i], name)) return true;
    return false;
}

/* ------------------------------------------------------------------ */
/* Type resolution                                                      */
/* ------------------------------------------------------------------ */

typedef enum { RS_OK, RS_ERR, RS_CYCLE } ResolveResult;

static Type *resolve_type(Sem *s, Type *t, StructDecl *owner);

static Type *resolve_struct_type(Sem *s, Type *t, StructDecl *owner) {
    if (t->sdecl) return t;                      /* already resolved */
    StructDecl *sd = sem_find_struct(s, t->name_hint);
    if (!sd) {
        Loc l = t->loc_hint.file ? t->loc_hint : (owner ? owner->loc : loc_make(NULL, 0, 0));
        diag_error(s->diag, l, "unknown type '%s'", t->name_hint);
        return NULL;
    }
    if (sd->resolving) {                          /* containment cycle */
        diag_error(s->diag, sd->loc,
                   "struct '%s' cannot contain itself by value; use a pointer instead", sd->name);
        return NULL;
    }
    return ty_struct(s->arena, sd);
}

static Type *resolve_type(Sem *s, Type *t, StructDecl *owner) {
    if (!t) return NULL;
    switch (t->kind) {
    case TY_VOID: case TY_BOOL: case TY_STR: case TY_INT: case TY_FLOAT:
        return t;
    case TY_PTR:
        t->pointee = resolve_type(s, t->pointee, owner);
        return t->pointee ? t : NULL;
    case TY_ARRAY:
        t->elem = resolve_type(s, t->elem, owner);
        return t->elem ? t : NULL;
    case TY_STRUCT: {
        Type *r = resolve_struct_type(s, t, owner);
        return r;
    }
    }
    return t;
}

/* checks struct field types; sets StructDecl.resolved */
static void resolve_struct_decl(Sem *s, StructDecl *sd) {
    if (sd->resolved) return;
    sd->resolving = true;
    for (size_t i = 0; i < sd->nfields; i++) {
        FieldDecl *f = sd->fields[i];
        /* duplicate field names */
        for (size_t j = 0; j < i; j++) {
            if (!strcmp(sd->fields[j]->name, f->name)) {
                diag_error(s->diag, f->loc, "duplicate field '%s' in struct '%s'", f->name, sd->name);
            }
        }
        if (type_is_void(f->ty)) {
            diag_error(s->diag, f->loc, "struct field '%s' cannot have type void", f->name);
        }
        Type *r = resolve_type(s, f->ty, sd);
        if (r) f->ty = r;
    }
    sd->resolving = false;
    sd->resolved = true;
}

/* ------------------------------------------------------------------ */
/* Expression checking                                                  */
/* ------------------------------------------------------------------ */

static Type *check_expr(Sem *s, Expr *e, Type *expected);

static bool is_printable(Type *t) {
    return type_is_integer(t) || type_is_float(t) || type_is_bool(t) || type_is_str(t);
}

/* default type for an integer literal with no expectation */
static Type *int_literal_default(Sem *s, Expr *e) {
    if (int_fits(e->u.intlit.ival, e->u.intlit.neg, ty_i32())) return ty_i32();
    if (int_fits(e->u.intlit.ival, e->u.intlit.neg, ty_i64())) return ty_i64();
    diag_error(s->diag, e->loc, "integer literal is too large for the largest integer type (i64)");
    return ty_i64();
}

static Type *check_int_literal(Sem *s, Expr *e, Type *expected) {
    if (expected && type_is_integer(expected)) {
        if (!int_fits(e->u.intlit.ival, e->u.intlit.neg, expected)) {
            diag_error(s->diag, e->loc, "integer literal %s%llu is out of range for type %s",
                       e->u.intlit.neg ? "-" : "", (unsigned long long)e->u.intlit.ival,
                       type_name(expected));
            return NULL;
        }
        return expected;
    }
    if (expected && type_is_float(expected)) {
        diag_error(s->diag, e->loc,
                   "integer literal used where %s was expected; Zag does not implicitly convert integers to floats",
                   type_name(expected));
        diag_hint(s->diag, "use an explicit cast, e.g. `%s as f64`", e->u.intlit.neg ? "(-value)" : "value");
        return NULL;
    }
    return int_literal_default(s, e);
}

static void check_call_args(Sem *s, Expr *e, FnDecl *fd) {
    if (e->u.call.nargs != fd->nparams) {
        diag_error(s->diag, e->loc, "function '%s' expects %d argument%s, got %d",
                   fd->qualname, (int)fd->nparams, fd->nparams == 1 ? "" : "s", (int)e->u.call.nargs);
        return;
    }
    for (size_t i = 0; i < e->u.call.nargs; i++) {
        Type *want = fd->params[i]->ty;
        Type *got = check_expr(s, e->u.call.args[i], want);
        if (!got) continue;
        if (!type_eq(got, want)) {
            diag_error(s->diag, e->u.call.args[i]->loc,
                       "argument %d to '%s' has type %s, expected %s",
                       (int)(i + 1), fd->qualname, type_name(got), type_name(want));
            diag_hint(s->diag, "Zag does not implicitly convert between types; use `as` to cast");
        }
    }
}

/* builtin intrinsics: print, len, alloc, free */
static Type *check_builtin_call(Sem *s, Expr *e, int which) {
    switch (which) {
    case BI_PRINT: {
        if (e->u.call.nargs != 1) {
            diag_error(s->diag, e->loc, "print takes exactly 1 argument, got %d", (int)e->u.call.nargs);
            return ty_void();
        }
        Type *t = check_expr(s, e->u.call.args[0], NULL);
        if (!t) return ty_void();
        if (!is_printable(t)) {
            diag_error(s->diag, e->u.call.args[0]->loc,
                       "cannot print a value of type %s", type_name(t));
            return ty_void();
        }
        return ty_void();
    }
    case BI_LEN: {
        if (e->u.call.nargs != 1) {
            diag_error(s->diag, e->loc, "len takes exactly 1 argument, got %d", (int)e->u.call.nargs);
            return ty_usize();
        }
        Type *t = check_expr(s, e->u.call.args[0], NULL);
        if (!t) return ty_usize();
        if (!type_is_str(t)) {
            diag_error(s->diag, e->u.call.args[0]->loc,
                       "len expects a str, got %s", type_name(t));
            return ty_usize();
        }
        return ty_usize();
    }
    case BI_ALLOC: {
        if (e->u.call.nargs != 2) {
            diag_error(s->diag, e->loc, "alloc takes a type and a count, got %d arguments", (int)e->u.call.nargs);
            return NULL;
        }
        /* first argument is a type name */
        Expr *a0 = e->u.call.args[0];
        if (a0->kind != EX_IDENT) {
            diag_error(s->diag, a0->loc, "the first argument to alloc must be a type name");
            return NULL;
        }
        Type *elem = type_from_name(s->arena, a0->u.ident.name);
        if (!elem) {
            StructDecl *sd = sem_find_struct(s, a0->u.ident.name);
            if (!sd) {
                diag_error(s->diag, a0->loc, "unknown type '%s' in alloc", a0->u.ident.name);
                return NULL;
            }
            elem = ty_struct(s->arena, sd);
        }
        if (type_is_void(elem)) {
            diag_error(s->diag, a0->loc, "cannot allocate void");
            return NULL;
        }
        e->u.call.args[0] = NULL;   /* type marker; not an expression */
        e->alloc_elem = elem;
        Type *cnt = check_expr(s, e->u.call.args[1], NULL);
        if (!cnt) return NULL;
        if (!type_is_integer(cnt)) {
            diag_error(s->diag, e->u.call.args[1]->loc,
                       "alloc count must be an integer, got %s", type_name(cnt));
            return NULL;
        }
        return ty_ptr(s->arena, elem, true);
    }
    case BI_FREE: {
        if (e->u.call.nargs != 1) {
            diag_error(s->diag, e->loc, "free takes exactly 1 argument, got %d", (int)e->u.call.nargs);
            return ty_void();
        }
        Type *t = check_expr(s, e->u.call.args[0], NULL);
        if (!t) return ty_void();
        if (!type_is_ptr(t) && !type_is_str(t)) {
            diag_error(s->diag, e->u.call.args[0]->loc,
                       "free expects a pointer or a str, got %s", type_name(t));
            diag_hint(s->diag, "str values produced by concatenation are owned; string literals and slices are not");
            return ty_void();
        }
        return ty_void();
    }
    }
    return NULL;
}

static Type *check_call(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    Expr *callee = e->u.call.callee;

    if (callee->kind == EX_IDENT) {
        const char *name = callee->u.ident.name;
        if (!strcmp(name, "print"))  { e->builtin = BI_PRINT;  return check_builtin_call(s, e, BI_PRINT); }
        if (!strcmp(name, "len"))   { e->builtin = BI_LEN;   return check_builtin_call(s, e, BI_LEN); }
        if (!strcmp(name, "alloc")) { e->builtin = BI_ALLOC;  return check_builtin_call(s, e, BI_ALLOC); }
        if (!strcmp(name, "free"))  { e->builtin = BI_FREE;   return check_builtin_call(s, e, BI_FREE); }

        /* shadowed by a local variable? variables cannot be called */
        VarSym *shadow = scope_find_local(s->scope, name);
        FnDecl *fd = sem_find_fn(s, name);
        if (!fd) {
            diag_error(s->diag, e->loc, "unknown function '%s'", name);
            if (shadow)
                diag_hint(s->diag, "'%s' names a local variable here", name);
            else
                diag_hint(s->diag, "is the function declared, or the module imported?");
            return NULL;
        }
        e->fn = fd;
        check_call_args(s, e, fd);
        return fd->ret;
    }

    if (callee->kind == EX_FIELD && callee->u.field.base->kind == EX_IDENT) {
        const char *mod = callee->u.field.base->u.ident.name;
        const char *fname = callee->u.field.name;

        /* memory.size_of(TYPE): compile-time intrinsic */
        if (!strcmp(mod, "memory") && !strcmp(fname, "size_of") && e->u.call.nargs == 1) {
            Expr *a0 = e->u.call.args[0];
            if (a0 && a0->kind == EX_IDENT) {
                Type *ty = type_from_name(s->arena, a0->u.ident.name);
                if (!ty) {
                    StructDecl *sd = sem_find_struct(s, a0->u.ident.name);
                    if (sd) ty = ty_struct(s->arena, sd);
                }
                if (ty && !type_is_void(ty)) {
                    e->builtin = BI_SIZEOF;
                    e->alloc_elem = ty;
                    e->u.call.args[0] = NULL;   /* type marker, not an expression */
                    return ty_usize();
                }
            }
        }

        if (is_module_name(s, mod)) {
            FnDecl *fd = sem_find_fn(s, arena_sprintf(s->arena, "%s.%s", mod, fname));
            if (!fd) {
                diag_error(s->diag, e->loc, "module '%s' has no function '%s'", mod, fname);
                return NULL;
            }
            e->fn = fd;
            check_call_args(s, e, fd);
            return fd->ret;
        }
        diag_error(s->diag, e->loc, "unknown module '%s'", mod);
        diag_hint(s->diag, "import the module first with `import %s;`", mod);
        return NULL;
    }

    diag_error(s->diag, e->loc, "expression cannot be called as a function");
    return NULL;
}

static Type *check_index(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    Type *base = check_expr(s, e->u.index.base, NULL);
    if (!base) return NULL;
    if (type_is_array(base)) {
        Type *idx = check_expr(s, e->u.index.index, NULL);
        if (!idx) return NULL;
        if (!type_is_integer(idx)) {
            diag_error(s->diag, e->u.index.index->loc,
                       "array index must be an integer, got %s", type_name(idx));
            return NULL;
        }
        /* negative index literals are rejected statically */
        if (e->u.index.index->kind == EX_INT && e->u.index.index->u.intlit.neg) {
            diag_error(s->diag, e->u.index.index->loc, "array index cannot be negative");
            return NULL;
        }
        e->is_lvalue = e->u.index.base->is_lvalue;
        e->is_mut_lvalue = e->u.index.base->is_mut_lvalue;
        return base->elem;
    }
    if (type_is_str(base)) {
        diag_error(s->diag, e->loc, "strings are indexed with slices: use s[start..end]");
        return NULL;
    }
    if (type_is_ptr(base)) {
        if (type_is_void(base->pointee)) {
            diag_error(s->diag, e->loc, "cannot index a pointer to void");
            return NULL;
        }
        if (!s->in_unsafe) {
            diag_error(s->diag, e->loc, "pointer indexing has no bounds check and requires an 'unsafe' block");
            diag_hint(s->diag, "wrap the access: unsafe { p[i] = v; }");
            return NULL;
        }
        Type *idx = check_expr(s, e->u.index.index, NULL);
        if (!idx) return NULL;
        if (!type_is_integer(idx)) {
            diag_error(s->diag, e->u.index.index->loc,
                       "pointer index must be an integer, got %s", type_name(idx));
            return NULL;
        }
        e->is_lvalue = true;
        e->is_mut_lvalue = base->ptr_mut;
        return base->pointee;
    }
    diag_error(s->diag, e->loc, "type %s cannot be indexed", type_name(base));
    return NULL;
}

static Type *check_slice(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    Type *base = check_expr(s, e->u.slice.base, NULL);
    if (!base) return NULL;
    if (!type_is_str(base)) {
        diag_error(s->diag, e->loc, "slicing is only supported for str, got %s", type_name(base));
        return NULL;
    }
    /* bounds: integer literals adapt to the other bound's type */
    Expr *loe = e->u.slice.lo, *hie = e->u.slice.hi;
    bool lo_lit = (loe && loe->kind == EX_INT);
    bool hi_lit = (hie && hie->kind == EX_INT);
    Type *lo = NULL, *hi = NULL;
    if (lo_lit && !hi_lit) {
        hi = check_expr(s, hie, NULL);
        lo = check_expr(s, loe, hi);
    } else if (hi_lit && !lo_lit) {
        lo = check_expr(s, loe, NULL);
        hi = check_expr(s, hie, lo);
    } else {
        lo = check_expr(s, loe, NULL);
        hi = check_expr(s, hie, lo);
    }
    if (!lo || !hi) return NULL;
    if (!type_is_integer(lo) || !type_is_integer(hi)) {
        diag_error(s->diag, e->loc, "slice bounds must be integers");
        return NULL;
    }
    if (!type_eq(lo, hi)) {
        diag_error(s->diag, e->loc, "slice bounds have different types (%s vs %s); casts are required",
                   type_name(lo), type_name(hi));
        return NULL;
    }
    return ty_str();
}

static Type *check_field(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    Type *base = check_expr(s, e->u.field.base, NULL);
    if (!base) return NULL;
    if (!type_is_struct(base)) {
        if (type_is_ptr(base)) {
            diag_error(s->diag, e->loc, "field access on a pointer requires an explicit dereference: (*p).field");
            return NULL;
        }
        diag_error(s->diag, e->loc, "type %s has no fields", type_name(base));
        return NULL;
    }
    StructDecl *sd = base->sdecl;
    for (size_t i = 0; i < sd->nfields; i++) {
        if (!strcmp(sd->fields[i]->name, e->u.field.name)) {
            e->field = sd->fields[i];
            e->is_lvalue = e->u.field.base->is_lvalue;
            e->is_mut_lvalue = e->u.field.base->is_mut_lvalue;
            return sd->fields[i]->ty;
        }
    }
    diag_error(s->diag, e->loc, "struct '%s' has no field '%s'", sd->name, e->u.field.name);
    /* suggest a similar field */
    for (size_t i = 0; i < sd->nfields; i++) {
        if (!strcmp(sd->fields[i]->name, e->u.field.name)) continue;
    }
    return NULL;
}

static Type *check_struct_lit(Sem *s, Expr *e, Type *expected) {
    StructDecl *sd = sem_find_struct(s, e->u.structlit.struct_name);
    if (!sd) {
        diag_error(s->diag, e->loc, "unknown struct '%s' in struct literal", e->u.structlit.struct_name);
        return NULL;
    }
    e->sdecl = sd;
    Type *ty = ty_struct(s->arena, sd);
    if (expected && !type_eq(expected, ty)) {
        diag_error(s->diag, e->loc, "struct literal of type %s used where %s was expected",
                   type_name(ty), type_name(expected));
    }

    /* every field exactly once */
    bool *seen = (bool *)arena_calloc(s->arena, sd->nfields * sizeof(bool));
    for (size_t i = 0; i < e->u.structlit.nfields; i++) {
        FieldInit *fi = e->u.structlit.fields[i];
        int found = -1;
        for (size_t j = 0; j < sd->nfields; j++)
            if (!strcmp(sd->fields[j]->name, fi->name)) { found = (int)j; break; }
        if (found < 0) {
            diag_error(s->diag, fi->loc, "struct '%s' has no field '%s'", sd->name, fi->name);
            continue;
        }
        if (seen[found]) {
            diag_error(s->diag, fi->loc, "field '%s' initialized more than once", fi->name);
            continue;
        }
        seen[found] = true;
        Type *vt = check_expr(s, fi->val, sd->fields[found]->ty);
        if (vt && !type_eq(vt, sd->fields[found]->ty)) {
            diag_error(s->diag, fi->val->loc, "field '%s' has type %s, initializer has type %s",
                       fi->name, type_name(sd->fields[found]->ty), type_name(vt));
        }
    }
    for (size_t j = 0; j < sd->nfields; j++) {
        if (!seen[j]) {
            diag_error(s->diag, e->loc, "missing field '%s' in '%s' literal", sd->fields[j]->name, sd->name);
        }
    }
    return ty;
}

static Type *check_arr_lit(Sem *s, Expr *e, Type *expected) {
    Type *elemty = NULL;
    size_t want_len = 0;
    bool have_expected = false;
    if (expected && type_is_array(expected)) {
        elemty = expected->elem;
        want_len = (size_t)expected->arr_len;
        have_expected = true;
    }

    /* repeat literal: [value; count] */
    if (e->u.arrlit.repeat) {
        Type *t = check_expr(s, e->u.arrlit.elems[0], elemty);
        if (!t) return NULL;
        if (!elemty) elemty = t;
        if (!type_eq(t, elemty)) {
            diag_error(s->diag, e->loc, "repeat element has type %s, expected %s",
                       type_name(t), type_name(elemty));
            return NULL;
        }
        if (have_expected && e->u.arrlit.rep_count != want_len) {
            diag_error(s->diag, e->loc, "repeat literal count %d does not match the declared length %d",
                       (int)e->u.arrlit.rep_count, (int)want_len);
            return NULL;
        }
        e->arrlit_elem = elemty;
        e->u.arrlit.nelems = e->u.arrlit.rep_count;
        return ty_array(s->arena, elemty, e->u.arrlit.rep_count);
    }

    if (e->u.arrlit.nelems == 0) {
        diag_error(s->diag, e->loc, "empty array literals are not supported without a type annotation");
        return NULL;
    }
    /* check the first element with (possibly) the expected element type to
     * anchor literal adaptation, then require all others to match it */
    Type *first = check_expr(s, e->u.arrlit.elems[0], elemty);
    if (!first) return NULL;
    if (!elemty) elemty = first;
    for (size_t i = 0; i < e->u.arrlit.nelems; i++) {
        Type *t;
        if (i == 0) t = first;
        else {
            t = check_expr(s, e->u.arrlit.elems[i], elemty);
            if (!t) return NULL;
        }
        if (!type_eq(t, elemty)) {
            diag_error(s->diag, e->u.arrlit.elems[i]->loc,
                       "array literal element %d has type %s, expected %s",
                       (int)(i + 1), type_name(t), type_name(elemty));
            return NULL;
        }
    }
    if (have_expected && e->u.arrlit.nelems != want_len) {
        diag_error(s->diag, e->loc, "array literal has %d elements, but the declared type has %d",
                   (int)e->u.arrlit.nelems, (int)want_len);
        return NULL;
    }
    e->arrlit_elem = elemty;
    return ty_array(s->arena, elemty, e->u.arrlit.nelems);
}

static Type *check_cast(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    Type *from = check_expr(s, e->u.cast.e, NULL);
    if (!from) return NULL;
    Type *to = resolve_type(s, e->u.cast.to, NULL);
    if (!to) return NULL;
    e->u.cast.to = to;
    bool ok = (type_is_numeric(from) || type_is_bool(from)) &&
              (type_is_numeric(to) || type_is_bool(to));
    if (!ok) {
        diag_error(s->diag, e->loc, "cannot cast %s to %s (only numeric casts are supported in v0.0.1)",
                   type_name(from), type_name(to));
        return NULL;
    }
    return to;
}

static Type *check_addr(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    Type *inner = check_expr(s, e->u.addr.e, NULL);
    if (!inner) return NULL;
    if (!e->u.addr.e->is_lvalue) {
        diag_error(s->diag, e->loc, "cannot take the address of a temporary value");
        return NULL;
    }
    if (type_is_void(inner)) {
        diag_error(s->diag, e->loc, "cannot take the address of a void value");
        return NULL;
    }
    if (e->u.addr.is_mut && !e->u.addr.e->is_mut_lvalue) {
        diag_error(s->diag, e->loc, "cannot take '&mut' of an immutable value");
        diag_hint(s->diag, "declare the value with 'mut' or use a non-mut '&' borrow");
        return NULL;
    }
    return ty_ptr(s->arena, inner, e->u.addr.is_mut);
}

static Type *check_deref(Sem *s, Expr *e, Type *expected) {
    (void)expected;
    if (!s->in_unsafe) {
        diag_error(s->diag, e->loc, "raw pointer dereference requires an 'unsafe' block");
        diag_hint(s->diag, "wrap the operation: unsafe { *p = value; }");
        /* continue typing to produce more diagnostics if possible */
    }
    Type *inner = check_expr(s, e->u.deref, NULL);
    if (!inner) return NULL;
    if (!type_is_ptr(inner)) {
        diag_error(s->diag, e->loc, "cannot dereference %s (expected a pointer)", type_name(inner));
        return NULL;
    }
    if (type_is_void(inner->pointee)) {
        diag_error(s->diag, e->loc, "cannot dereference a pointer to void");
        return NULL;
    }
    e->is_lvalue = true;
    e->is_mut_lvalue = inner->ptr_mut;
    return inner->pointee;
}

static Type *check_unary(Sem *s, Expr *e, Type *expected) {
    Type *t = check_expr(s, e->u.unary.e, expected);
    if (!t) return NULL;
    switch (e->u.unary.op) {
    case UN_NEG:
        if (!type_is_integer(t) && !type_is_float(t)) {
            diag_error(s->diag, e->loc, "unary '-' requires a numeric operand, got %s", type_name(t));
            return NULL;
        }
        return t;
    case UN_NOT:
        if (!type_is_bool(t)) {
            diag_error(s->diag, e->loc, "'!' requires a bool operand, got %s", type_name(t));
            return NULL;
        }
        return ty_bool();
    case UN_BITNOT:
        if (!type_is_integer(t)) {
            diag_error(s->diag, e->loc, "'~' requires an integer operand, got %s", type_name(t));
            return NULL;
        }
        return t;
    }
    return NULL;
}

static Type *check_binary(Sem *s, Expr *e, Type *expected) {
    BinOp op = e->u.binary.op;
    Type *lt = check_expr(s, e->u.binary.l, expected);
    if (!lt) return NULL;
    /* give the right operand a chance to adapt its literals to the left type */
    Type *rt = check_expr(s, e->u.binary.r, lt);
    if (!rt) return NULL;

    bool eq_op = (op == BIN_EQ || op == BIN_NE);
    bool cmp_op = (op == BIN_LT || op == BIN_GT || op == BIN_LE || op == BIN_GE);
    bool logic = (op == BIN_AND || op == BIN_OR);
    bool bits = (op == BIN_BITAND || op == BIN_BITOR || op == BIN_BITXOR || op == BIN_SHL || op == BIN_SHR);
    bool arith = (op == BIN_ADD || op == BIN_SUB || op == BIN_MUL || op == BIN_DIV || op == BIN_MOD);

    if (type_is_str(lt)) {
        if (op == BIN_ADD && type_is_str(rt)) return ty_str();          /* concatenation */
        if ((eq_op) && type_is_str(rt)) return ty_bool();               /* content equality */
        diag_error(s->diag, e->loc, "operator '%s' is not defined for str (supported: + == !=)",
                   binop_name(op));
        return NULL;
    }
    if (type_is_ptr(lt)) {
        if (eq_op && type_eq(lt, rt)) return ty_bool();
        if (eq_op && type_is_ptr(rt)) {
            diag_error(s->diag, e->loc, "cannot compare pointer types %s and %s",
                       type_name(lt), type_name(rt));
            return NULL;
        }
        diag_error(s->diag, e->loc, "operator '%s' is not defined for pointers (only == and !=)",
                   binop_name(op));
        return NULL;
    }
    if (logic) {
        if (!type_is_bool(lt) || !type_is_bool(rt)) {
            diag_error(s->diag, e->loc, "'%s' requires bool operands, got %s and %s",
                       binop_name(op), type_name(lt), type_name(rt));
            return NULL;
        }
        return ty_bool();
    }
    if (type_is_bool(lt)) {
        if (eq_op && type_is_bool(rt)) return ty_bool();
        diag_error(s->diag, e->loc, "operator '%s' is not defined for bool (supported: == != && || !)",
                   binop_name(op));
        return NULL;
    }
    if (type_is_integer(lt) && type_is_integer(rt)) {
        if (!type_eq(lt, rt)) {
            diag_error(s->diag, e->loc, "operator '%s' on mixed integer types %s and %s",
                       binop_name(op), type_name(lt), type_name(rt));
            diag_hint(s->diag, "Zag does not implicitly convert between integer types; cast with `as`");
            return NULL;
        }
        if (op == BIN_MOD || op == BIN_DIV) {
            /* static divide/modulo by zero on literals */
            if (e->u.binary.r->kind == EX_INT && e->u.binary.r->u.intlit.ival == 0 && !e->u.binary.r->u.intlit.neg) {
                diag_error(s->diag, e->loc, "%s by zero", op == BIN_DIV ? "division" : "remainder");
                return NULL;
            }
        }
        if (cmp_op || eq_op) return ty_bool();
        return lt;
    }
    if (type_is_float(lt) && type_is_float(rt)) {
        if (!type_eq(lt, rt)) {
            diag_error(s->diag, e->loc, "operator '%s' on mixed float types %s and %s",
                       binop_name(op), type_name(lt), type_name(rt));
            return NULL;
        }
        if (op == BIN_MOD) {
            diag_error(s->diag, e->loc, "'%%' is not defined for floats in v0.0.1");
            return NULL;
        }
        if (cmp_op || eq_op) return ty_bool();
        return lt;
    }
    if (arith && type_is_integer(lt) && type_is_float(rt)) {
        diag_error(s->diag, e->loc, "operator '%s' on mixed types %s and %s; cast with `as`",
                   binop_name(op), type_name(lt), type_name(rt));
        return NULL;
    }
    if (cmp_op || eq_op) {
        diag_error(s->diag, e->loc, "cannot compare %s with %s", type_name(lt), type_name(rt));
        return NULL;
    }
    (void)bits;
    diag_error(s->diag, e->loc, "operator '%s' is not defined for %s and %s",
               binop_name(op), type_name(lt), type_name(rt));
    return NULL;
}

static Type *check_expr_inner(Sem *s, Expr *e, Type *expected);

static Type *check_expr(Sem *s, Expr *e, Type *expected) {
    Type *t = check_expr_inner(s, e, expected);
    if (t) e->type = t;
    return t;
}

static Type *check_expr_inner(Sem *s, Expr *e, Type *expected) {
    if (!e) return NULL;
    switch (e->kind) {
    case EX_INT:    return check_int_literal(s, e, expected);
    case EX_FLOAT: {
        if (expected && type_is_float(expected)) return expected;
        return ty_f64();
    }
    case EX_BOOL:   return ty_bool();
    case EX_STRING: return ty_str();
    case EX_IDENT: {
        VarSym *v = scope_find_local(s->scope, e->u.ident.name);
        if (!v) {
            /* give a helpful suggestion for typos of known names */
            diag_error(s->diag, e->loc, "unknown identifier '%s'", e->u.ident.name);
            diag_hint(s->diag, "check the spelling, or declare it before use");
            return NULL;
        }
        e->sym = v;
        e->is_lvalue = true;
        e->is_mut_lvalue = v->is_mut;
        return v->ty;
    }
    case EX_BINARY: return check_binary(s, e, expected);
    case EX_UNARY:  return check_unary(s, e, expected);
    case EX_CALL:   return check_call(s, e, expected);
    case EX_INDEX:  return check_index(s, e, expected);
    case EX_SLICE:  return check_slice(s, e, expected);
    case EX_FIELD:  return check_field(s, e, expected);
    case EX_STRUCT_LIT: return check_struct_lit(s, e, expected);
    case EX_ARR_LIT: return check_arr_lit(s, e, expected);
    case EX_CAST:   return check_cast(s, e, expected);
    case EX_ADDR:   return check_addr(s, e, expected);
    case EX_DEREF:  return check_deref(s, e, expected);
    case EX_RANGE:
        diag_error(s->diag, e->loc, "range expressions are only allowed in for-loop headers");
        return NULL;
    case EX_ASSIGN:
        diag_error(s->diag, e->loc, "assignment is a statement, not an expression");
        return NULL;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Statements                                                           */
/* ------------------------------------------------------------------ */

/* Does execution of this statement guarantee the enclosing scope ends? */
static bool stmt_terminates(Stmt *st) {
    if (!st) return false;
    switch (st->kind) {
    case ST_RETURN:
        return true;
    case ST_IF:
        return st->u.ifs.elseb && stmt_terminates(st->u.ifs.thenb) && stmt_terminates(st->u.ifs.elseb);
    case ST_BLOCK: {
        for (size_t i = 0; i < st->u.block.n; i++)
            if (stmt_terminates(st->u.block.stmts[i])) return true;
        return false;
    }
    case ST_UNSAFE:
        return stmt_terminates(st->u.unsafe_block);
    default:
        return false;
    }
}

static void check_stmt(Sem *s, Stmt *st);

static void check_block_inner(Sem *s, Stmt *blk) {
    for (size_t i = 0; i < blk->u.block.n; i++)
        check_stmt(s, blk->u.block.stmts[i]);
}

static void check_var_decl(Sem *s, Stmt *st) {
    Type *annotated = NULL;
    if (st->u.var.ty) {
        annotated = resolve_type(s, st->u.var.ty, NULL);
        if (!annotated) return;
        st->u.var.ty = annotated;
        if (type_is_void(annotated)) {
            diag_error(s->diag, st->loc, "variable '%s' cannot have type void", st->u.var.name);
            return;
        }
    }
    if (!st->u.var.init) {
        diag_error(s->diag, st->loc, "variable '%s' must be initialized at declaration", st->u.var.name);
        diag_hint(s->diag, "v0.0.1 has no uninitialized variables; use `let x: T = value;`");
        return;
    }
    Type *it = check_expr(s, st->u.var.init, annotated);
    if (!it) return;
    if (type_is_void(it)) {
        diag_error(s->diag, st->loc, "cannot assign a void value to '%s'", st->u.var.name);
        return;
    }
    if (annotated && !type_eq(annotated, it)) {
        diag_error(s->diag, st->u.var.init->loc, "variable '%s' declared as %s, initializer has type %s",
                   st->u.var.name, type_name(annotated), type_name(it));
        diag_hint(s->diag, "use an explicit cast if the conversion is intended");
        return;
    }
    Type *final = annotated ? annotated : it;
    st->u.var.sym = scope_declare(s, st->u.var.name, final, st->u.var.is_mut, st->loc, false);
}

static void check_assign(Sem *s, Stmt *st) {
    Expr *target = st->u.assign.target;
    Type *tt = check_expr(s, target, NULL);
    if (!tt) return;
    if (!target->is_lvalue) {
        diag_error(s->diag, target->loc, "left side of assignment is not assignable");
        return;
    }
    if (!target->is_mut_lvalue) {
        diag_error(s->diag, target->loc, "cannot assign to immutable value");
        diag_hint(s->diag, "declare it mutable with 'mut name: T = ...'");
        return;
    }
    Type *vt = check_expr(s, st->u.assign.value, tt);
    if (!vt) return;
    if (!type_eq(tt, vt)) {
        diag_error(s->diag, st->loc, "assigning %s to a target of type %s", type_name(vt), type_name(tt));
    }
}

static void check_compound_assign(Sem *s, Stmt *st) {
    Expr *target = st->u.compound.target;
    Type *tt = check_expr(s, target, NULL);
    if (!tt) return;
    if (!target->is_lvalue) {
        diag_error(s->diag, target->loc, "left side of compound assignment is not assignable");
        return;
    }
    if (!target->is_mut_lvalue) {
        diag_error(s->diag, target->loc, "cannot assign to immutable value");
        return;
    }
    Type *vt = check_expr(s, st->u.compound.value, tt);
    if (!vt) return;
    BinOp op = st->u.compound.op;
    if (type_is_str(tt) && op == BIN_ADD && type_is_str(vt)) return;   /* s += t */
    if (type_is_integer(tt) && type_eq(tt, vt)) return;
    if (type_is_float(tt) && type_eq(tt, vt)) return;
    diag_error(s->diag, st->loc, "operator '%s=' is not defined for %s and %s",
               binop_name(op), type_name(tt), type_name(vt));
}

static void check_if(Sem *s, Stmt *st) {
    Type *ct = check_expr(s, st->u.ifs.cond, NULL);
    if (ct && !type_is_bool(ct)) {
        diag_error(s->diag, st->u.ifs.cond->loc, "if condition must be bool, got %s", type_name(ct));
        diag_hint(s->diag, "compare explicitly, e.g. `x != 0`");
    }
    scope_push(s);
    check_block_inner(s, st->u.ifs.thenb);
    scope_pop(s);
    if (st->u.ifs.elseb) {
        if (st->u.ifs.elseb->kind == ST_BLOCK) {
            scope_push(s);
            check_block_inner(s, st->u.ifs.elseb);
            scope_pop(s);
        } else {
            check_stmt(s, st->u.ifs.elseb);   /* else-if chain */
        }
    }
}

static void check_while(Sem *s, Stmt *st) {
    Type *ct = check_expr(s, st->u.whiles.cond, NULL);
    if (ct && !type_is_bool(ct)) {
        diag_error(s->diag, st->u.whiles.cond->loc, "while condition must be bool, got %s", type_name(ct));
    }
    scope_push(s);
    s->loop_depth++;
    check_block_inner(s, st->u.whiles.body);
    s->loop_depth--;
    scope_pop(s);
}

static void check_for(Sem *s, Stmt *st) {
    if (!st->u.fors.hi) {
        diag_error(s->diag, st->loc, "for loops require a range: `for i in start..end { ... }`");
        return;
    }
    /* range bounds: integer literals adapt to the other bound's type */
    Expr *lo = st->u.fors.lo, *hi = st->u.fors.hi;
    bool lo_lit = (lo->kind == EX_INT);
    bool hi_lit = (hi && hi->kind == EX_INT);
    Type *lt = NULL, *ht = NULL;
    if (lo_lit && !hi_lit) {
        ht = check_expr(s, hi, NULL);
        lt = check_expr(s, lo, ht);
    } else if (hi_lit && !lo_lit) {
        lt = check_expr(s, lo, NULL);
        ht = check_expr(s, hi, lt);
    } else {
        lt = check_expr(s, lo, NULL);
        ht = check_expr(s, hi, lt);
    }
    if (!lt || !ht) return;
    if (!type_is_integer(lt) || !type_is_integer(ht) || !type_eq(lt, ht)) {
        diag_error(s->diag, st->loc, "for-range bounds must be the same integer type (%s vs %s)",
                   type_name(lt), type_name(ht));
        return;
    }
    scope_push(s);
    st->u.fors.sym = scope_declare(s, st->u.fors.varname, lt, false, st->u.fors.var_loc, false);
    s->loop_depth++;
    check_block_inner(s, st->u.fors.body);
    s->loop_depth--;
    scope_pop(s);
}

static void check_return(Sem *s, Stmt *st) {
    Type *rt = s->cur_fn->ret;
    if (type_is_void(rt)) {
        if (st->u.ret_expr) {
            diag_error(s->diag, st->loc, "void function cannot return a value");
        }
        return;
    }
    if (!st->u.ret_expr) {
        diag_error(s->diag, st->loc, "function '%s' must return a %s value",
                   s->cur_fn->qualname, type_name(rt));
        return;
    }
    Type *vt = check_expr(s, st->u.ret_expr, rt);
    if (!vt) return;
    if (!type_eq(rt, vt)) {
        diag_error(s->diag, st->u.ret_expr->loc, "returning %s from a function declared to return %s",
                   type_name(vt), type_name(rt));
    }
}

static void check_stmt(Sem *s, Stmt *st) {
    if (!st) return;
    switch (st->kind) {
    case ST_VAR: check_var_decl(s, st); break;
    case ST_ASSIGN: check_assign(s, st); break;
    case ST_COMPOUND: check_compound_assign(s, st); break;
    case ST_IF: check_if(s, st); break;
    case ST_WHILE: check_while(s, st); break;
    case ST_FOR: check_for(s, st); break;
    case ST_RETURN: check_return(s, st); break;
    case ST_BREAK:
        if (s->loop_depth == 0)
            diag_error(s->diag, st->loc, "'break' outside of a loop");
        break;
    case ST_CONTINUE:
        if (s->loop_depth == 0)
            diag_error(s->diag, st->loc, "'continue' outside of a loop");
        break;
    case ST_DEFER:
        check_stmt(s, st->u.defer_stmt);
        break;
    case ST_UNSAFE: {
        bool saved = s->in_unsafe;
        s->in_unsafe = true;
        scope_push(s);
        check_block_inner(s, st->u.unsafe_block);
        scope_pop(s);
        s->in_unsafe = saved;
        break;
    }
    case ST_BLOCK:
        scope_push(s);
        check_block_inner(s, st);
        scope_pop(s);
        break;
    case ST_EXPR: {
        check_expr(s, st->u.expr, NULL);
        break;
    }
    }
}

/* ------------------------------------------------------------------ */
/* Function bodies                                                       */
/* ------------------------------------------------------------------ */

static void check_fn_body(Sem *s, FnDecl *fd) {
    s->cur_fn = fd;
    s->in_unsafe = false;
    s->loop_depth = 0;
    scope_push(s);   /* function scope */
    for (size_t i = 0; i < fd->nparams; i++) {
        Param *pm = fd->params[i];
        for (size_t j = 0; j < i; j++) {
            if (!strcmp(fd->params[j]->name, pm->name)) {
                diag_error(s->diag, pm->loc, "duplicate parameter name '%s'", pm->name);
            }
        }
        pm->sym = scope_declare(s, pm->name, pm->ty, pm->is_mut, pm->loc, true);
    }
    if (fd->body)
        check_block_inner(s, fd->body);
    /* missing return */
    if (!type_is_void(fd->ret) && fd->body && !stmt_terminates(fd->body)) {
        diag_error(s->diag, fd->loc, "function '%s' can reach the end without returning a %s value",
                   fd->name, type_name(fd->ret));
        diag_hint(s->diag, "add a `return` statement, or an `else` branch that returns");
    }
    scope_pop(s);
    s->cur_fn = NULL;
}

/* ------------------------------------------------------------------ */
/* Driver                                                                */
/* ------------------------------------------------------------------ */

static void register_module(Sem *s, Module *m) {
    for (size_t i = 0; i < m->nfns; i++) {
        FnDecl *fd = m->fns[i];
        /* extern decls in std modules use a fixed symbol: zag_<mod>_<fn> */
        fd->symbol = arena_sprintf(s->arena, "zag_%s_%s", m->name, fd->name);
        register_fn(s, fd);
    }
    for (size_t i = 0; i < m->nstructs; i++)
        register_struct(s, m->structs[i]);
}

static void register_main_decls(Sem *s) {
    Program *prog = s->prog;
    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind == DECL_FN) {
            FnDecl *fd = d->u.fn;
            fd->qualname = fd->name;
            if (fd->is_extern) {
                diag_error(s->diag, fd->loc,
                           "'extern fn' declarations are only allowed inside standard-library modules");
                continue;
            }
            fd->symbol = !strcmp(fd->name, "main") ? "main" : arena_sprintf(s->arena, "zagfn_%s", fd->name);
            register_fn(s, fd);
        } else if (d->kind == DECL_STRUCT) {
            StructDecl *sd = d->u.st;
            sd->qualname = sd->name;
            register_struct(s, sd);
        }
    }
}

static void resolve_all_structs(Sem *s) {
    for (size_t i = 0; i < s->nstructs; i++)
        resolve_struct_decl(s, s->structs[i]);
}

static void resolve_fn_sigs(Sem *s) {
    for (size_t i = 0; i < s->nfns; i++) {
        FnDecl *fd = s->fns[i];
        for (size_t j = 0; j < fd->nparams; j++) {
            Type *r = resolve_type(s, fd->params[j]->ty, NULL);
            if (r) fd->params[j]->ty = r;
        }
        Type *r = resolve_type(s, fd->ret, NULL);
        if (r) fd->ret = r;
    }
}

int sem_analyze(Arena *arena, Program *prog, ModuleLoader *mods, Diag *diag) {
    Sem *s = (Sem *)arena_calloc(arena, sizeof(Sem));
    s->arena = arena;
    s->diag = diag;
    s->prog = prog;
    s->mods = mods;

    /* phase 1a: resolve imports; mod_import recursively loads the whole
     * import graph with cycle detection */
    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (d->kind != DECL_IMPORT) continue;
        mod_import(mods, d->u.im->module, d->u.im->loc);
    }
    /* register every loaded module (direct and transitive) */
    for (size_t i = 0; i < mods->nloaded; i++) {
        Module *m = mods->loaded[i];
        register_module(s, m);
        s->modules = (const char **)arena_resize(arena, (void **)s->modules,
                                                 s->nmodules * sizeof(const char *),
                                                 (s->nmodules + 1) * sizeof(const char *));
        s->modules[s->nmodules++] = m->name;
    }

    /* phase 1b: main-file declarations */
    register_main_decls(s);

    /* phase 2: types */
    resolve_all_structs(s);
    resolve_fn_sigs(s);

    /* main() entry point validation */
    FnDecl *main_fn = sem_find_fn(s, "main");
    if (!main_fn) {
        diag_error_file(diag, prog->filename, 1, 1, "no 'main' function found in '%s'", prog->filename);
        diag_hint(diag, "an executable program needs `fn main() -> i32 { ... }`");
    } else {
        if (main_fn->nparams != 0) {
            diag_error(diag, main_fn->loc, "'main' must not take parameters");
        }
        if (!(main_fn->ret->kind == TY_INT && main_fn->ret->bits == 32 && main_fn->ret->is_signed) &&
            !type_is_void(main_fn->ret)) {
            diag_error(diag, main_fn->loc,
                       "'main' must return i32 (or void); found %s", type_name(main_fn->ret));
        }
        main_fn->is_entry = true;
    }

    /* phase 3: function bodies (extern fns have none) */
    for (size_t i = 0; i < s->nfns; i++) {
        FnDecl *fd = s->fns[i];
        if (!fd->body || fd->analyzed) continue;
        fd->analyzed = true;
        check_fn_body(s, fd);
    }

    return diag_has_errors(diag) ? 1 : 0;
}
