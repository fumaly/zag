/* ast_print.c - canonical Zag source formatting from the AST.
 *
 * Formatting rules:
 *  - 4-space indentation, K&R braces;
 *  - one statement per line, single blank line between declarations;
 *  - operators are always space-separated;
 *  - comments are not preserved by the formatter (documented limitation).
 */
#include "ast_print.h"
#include "../types/types.h"

typedef struct {
    StrBuf sb;
    int indent;
} PP;

static void pp_stmt(PP *p, Stmt *st);

static void pp_indent(PP *p) {
    for (int i = 0; i < p->indent; i++) sb_puts(&p->sb, "    ");
}

static void pp_line(PP *p, const char *text) {
    pp_indent(p);
    sb_puts(&p->sb, text);
    sb_putc(&p->sb, '\n');
}

static void pp_body(PP *p, Stmt *blk) {
    if (!blk) return;
    p->indent++;
    for (size_t i = 0; i < blk->u.block.n; i++)
        pp_stmt(p, blk->u.block.stmts[i]);
    p->indent--;
}

static void pp_str_lit(StrBuf *sb, const char *s, size_t len) {
    sb_putc(sb, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '\n': sb_puts(sb, "\\n"); break;
        case '\t': sb_puts(sb, "\\t"); break;
        case '\r': sb_puts(sb, "\\r"); break;
        case '"':  sb_puts(sb, "\\\""); break;
        case '\\': sb_puts(sb, "\\\\"); break;
        default:
            if (c < 0x20 || c == 127) sb_printf(sb, "\\x%02x", c);
            else sb_putc(sb, (char)c);
        }
    }
    sb_putc(sb, '"');
}

static void pp_expr(StrBuf *sb, Expr *e) {
    if (!e) { sb_puts(sb, "<nil>"); return; }
    switch (e->kind) {
    case EX_INT:
        if (e->u.intlit.neg) sb_printf(sb, "-%llu", (unsigned long long)e->u.intlit.ival);
        else sb_printf(sb, "%llu", (unsigned long long)e->u.intlit.ival);
        break;
    case EX_FLOAT:
        sb_printf(sb, "%g", e->u.floatlit.fval);
        break;
    case EX_BOOL:
        sb_puts(sb, e->u.boollit.bval ? "true" : "false");
        break;
    case EX_STRING:
        pp_str_lit(sb, e->u.strlit.str, e->u.strlit.len);
        break;
    case EX_IDENT:
        sb_puts(sb, e->u.ident.name);
        break;
    case EX_BINARY:
        pp_expr(sb, e->u.binary.l);
        sb_printf(sb, " %s ", binop_name(e->u.binary.op));
        pp_expr(sb, e->u.binary.r);
        break;
    case EX_UNARY:
        sb_puts(sb, unop_name(e->u.unary.op));
        pp_expr(sb, e->u.unary.e);
        break;
    case EX_CALL:
        pp_expr(sb, e->u.call.callee);
        sb_putc(sb, '(');
        for (size_t i = 0; i < e->u.call.nargs; i++) {
            if (i) sb_puts(sb, ", ");
            pp_expr(sb, e->u.call.args[i]);
        }
        sb_putc(sb, ')');
        break;
    case EX_INDEX:
        pp_expr(sb, e->u.index.base);
        sb_putc(sb, '[');
        pp_expr(sb, e->u.index.index);
        sb_putc(sb, ']');
        break;
    case EX_SLICE:
        pp_expr(sb, e->u.slice.base);
        sb_putc(sb, '[');
        if (e->u.slice.lo) pp_expr(sb, e->u.slice.lo);
        sb_puts(sb, "..");
        if (e->u.slice.hi) pp_expr(sb, e->u.slice.hi);
        sb_putc(sb, ']');
        break;
    case EX_FIELD:
        pp_expr(sb, e->u.field.base);
        sb_printf(sb, ".%s", e->u.field.name);
        break;
    case EX_STRUCT_LIT:
        sb_printf(sb, "%s { ", e->u.structlit.struct_name);
        for (size_t i = 0; i < e->u.structlit.nfields; i++) {
            if (i) sb_puts(sb, ", ");
            sb_printf(sb, "%s: ", e->u.structlit.fields[i]->name);
            pp_expr(sb, e->u.structlit.fields[i]->val);
        }
        sb_puts(sb, " }");
        break;
    case EX_ARR_LIT:
        sb_putc(sb, '[');
        if (e->repeat) {
            /* [value; count]: elems[0] is the value, nelems the count */
            pp_expr(sb, e->u.arrlit.elems[0]);
            sb_printf(sb, "; %llu", (unsigned long long)e->u.arrlit.nelems);
        } else {
            for (size_t i = 0; i < e->u.arrlit.nelems; i++) {
                if (i) sb_puts(sb, ", ");
                pp_expr(sb, e->u.arrlit.elems[i]);
            }
        }
        sb_putc(sb, ']');
        break;
    case EX_CAST:
        pp_expr(sb, e->u.cast.e);
        sb_printf(sb, " as %s", type_name(e->u.cast.to));
        break;
    case EX_ADDR:
        sb_puts(sb, e->u.addr.is_mut ? "&mut " : "&");
        pp_expr(sb, e->u.addr.e);
        break;
    case EX_DEREF:
        sb_putc(sb, '*');
        pp_expr(sb, e->u.deref);
        break;
    case EX_RANGE:
        pp_expr(sb, e->u.range.lo);
        sb_puts(sb, "..");
        pp_expr(sb, e->u.range.hi);
        break;
    case EX_ASSIGN:
        pp_expr(sb, e->u.assign.target);
        sb_puts(sb, " = ");
        pp_expr(sb, e->u.assign.value);
        break;
    }
}


/* if / else-if / else chain */
static void pp_if_chain(PP *p, Stmt *st) {
    StrBuf head; sb_init(&head, p->sb.arena);
    sb_puts(&head, "if ");
    pp_expr(&head, st->u.ifs.cond);
    sb_puts(&head, " {");
    pp_line(p, sb_cstr(&head));
    pp_body(p, st->u.ifs.thenb);

    Stmt *elseb = st->u.ifs.elseb;
    while (elseb && elseb->kind == ST_IF) {
        StrBuf eh; sb_init(&eh, p->sb.arena);
        sb_puts(&eh, "} else if ");
        pp_expr(&eh, elseb->u.ifs.cond);
        sb_puts(&eh, " {");
        pp_line(p, sb_cstr(&eh));
        pp_body(p, elseb->u.ifs.thenb);
        elseb = elseb->u.ifs.elseb;
    }
    if (elseb) {
        pp_line(p, "} else {");
        pp_body(p, elseb);
    }
    pp_line(p, "}");
}

static void pp_stmt(PP *p, Stmt *st) {
    if (!st) return;
    Arena *a = p->sb.arena;
    switch (st->kind) {
    case ST_VAR: {
        StrBuf sb; sb_init(&sb, a);
        sb_printf(&sb, "%s%s", st->u.var.is_mut ? "mut " : "let ", st->u.var.name);
        if (st->u.var.ty) sb_printf(&sb, ": %s", type_name(st->u.var.ty));
        if (st->u.var.init) {
            sb_puts(&sb, " = ");
            pp_expr(&sb, st->u.var.init);
        }
        sb_puts(&sb, ";");
        pp_line(p, sb_cstr(&sb));
        break;
    }
    case ST_ASSIGN: {
        StrBuf sb; sb_init(&sb, a);
        pp_expr(&sb, st->u.assign.target);
        sb_puts(&sb, " = ");
        pp_expr(&sb, st->u.assign.value);
        sb_puts(&sb, ";");
        pp_line(p, sb_cstr(&sb));
        break;
    }
    case ST_COMPOUND: {
        StrBuf sb; sb_init(&sb, a);
        pp_expr(&sb, st->u.compound.target);
        sb_printf(&sb, " %s= ", binop_name(st->u.compound.op));
        pp_expr(&sb, st->u.compound.value);
        sb_puts(&sb, ";");
        pp_line(p, sb_cstr(&sb));
        break;
    }
    case ST_IF:
        pp_if_chain(p, st);
        break;
    case ST_WHILE: {
        StrBuf sb; sb_init(&sb, a);
        sb_puts(&sb, "while ");
        pp_expr(&sb, st->u.whiles.cond);
        sb_puts(&sb, " {");
        pp_line(p, sb_cstr(&sb));
        pp_body(p, st->u.whiles.body);
        pp_line(p, "}");
        break;
    }
    case ST_FOR: {
        StrBuf sb; sb_init(&sb, a);
        sb_printf(&sb, "for %s in ", st->u.fors.varname);
        pp_expr(&sb, st->u.fors.lo);
        if (st->u.fors.hi) {
            sb_puts(&sb, "..");
            pp_expr(&sb, st->u.fors.hi);
        }
        sb_puts(&sb, " {");
        pp_line(p, sb_cstr(&sb));
        pp_body(p, st->u.fors.body);
        pp_line(p, "}");
        break;
    }
    case ST_BREAK: pp_line(p, "break;"); break;
    case ST_CONTINUE: pp_line(p, "continue;"); break;
    case ST_RETURN: {
        if (st->u.ret_expr) {
            StrBuf sb; sb_init(&sb, a);
            sb_puts(&sb, "return ");
            pp_expr(&sb, st->u.ret_expr);
            sb_puts(&sb, ";");
            pp_line(p, sb_cstr(&sb));
        } else {
            pp_line(p, "return;");
        }
        break;
    }
    case ST_DEFER: {
        StrBuf sb; sb_init(&sb, a);
        sb_puts(&sb, "defer ");
        /* inline the deferred statement without its trailing newline */
        StrBuf inner; sb_init(&inner, a);
        PP sub; sub.sb = inner; sub.indent = 0;
        pp_stmt(&sub, st->u.defer_stmt);
        const char *it = sb_cstr(&inner);
        size_t il = strlen(it);
        if (il && it[il - 1] == '\n') il--;
        sb_putn(&sb, it, il);
        pp_line(p, sb_cstr(&sb));
        break;
    }
    case ST_UNSAFE: {
        pp_line(p, "unsafe {");
        pp_body(p, st->u.unsafe_block);
        pp_line(p, "}");
        break;
    }
    case ST_BLOCK: {
        pp_line(p, "{");
        pp_body(p, st);
        pp_line(p, "}");
        break;
    }
    case ST_EXPR: {
        StrBuf sb; sb_init(&sb, a);
        pp_expr(&sb, st->u.expr);
        sb_puts(&sb, ";");
        pp_line(p, sb_cstr(&sb));
        break;
    }
    }
}

static void pp_fn(PP *p, FnDecl *fd) {
    Arena *a = p->sb.arena;
    StrBuf sb; sb_init(&sb, a);
    if (fd->is_extern) sb_puts(&sb, "extern fn ");
    else sb_puts(&sb, "fn ");
    sb_puts(&sb, fd->name);
    sb_putc(&sb, '(');
    for (size_t j = 0; j < fd->nparams; j++) {
        if (j) sb_puts(&sb, ", ");
        sb_printf(&sb, "%s%s: %s", fd->params[j]->is_mut ? "mut " : "",
                  fd->params[j]->name, type_name(fd->params[j]->ty));
    }
    sb_putc(&sb, ')');
    if (!type_is_void(fd->ret)) sb_printf(&sb, " -> %s", type_name(fd->ret));
    if (fd->is_extern) {
        sb_puts(&sb, ";");
        pp_line(p, sb_cstr(&sb));
        return;
    }
    sb_puts(&sb, " {");
    pp_line(p, sb_cstr(&sb));
    pp_body(p, fd->body);
    pp_line(p, "}");
}

char *ast_print_program(Arena *arena, Program *prog) {
    PP p;
    sb_init(&p.sb, arena);
    p.indent = 0;

    for (size_t i = 0; i < prog->ndecls; i++) {
        Decl *d = prog->decls[i];
        if (i > 0) sb_putc(&p.sb, '\n');
        switch (d->kind) {
        case DECL_IMPORT:
            pp_line(&p, arena_sprintf(arena, "import %s;", d->u.im->module));
            break;
        case DECL_STRUCT: {
            pp_line(&p, arena_sprintf(arena, "struct %s {", d->u.st->name));
            p.indent++;
            for (size_t j = 0; j < d->u.st->nfields; j++) {
                FieldDecl *f = d->u.st->fields[j];
                pp_line(&p, arena_sprintf(arena, "%s: %s%s", f->name, type_name(f->ty),
                                          j + 1 < d->u.st->nfields ? "," : ""));
            }
            p.indent--;
            pp_line(&p, "}");
            break;
        }
        case DECL_FN:
            pp_fn(&p, d->u.fn);
            break;
        }
    }
    return arena_strdup(arena, sb_cstr(&p.sb));
}
