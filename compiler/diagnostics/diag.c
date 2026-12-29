/* diag.c - diagnostics implementation. */
#include "diag.h"

const char *diag_kind_name(DiagKind k) {
    switch (k) {
    case DIAG_ERROR:   return "error";
    case DIAG_WARNING: return "warning";
    case DIAG_NOTE:    return "note";
    }
    return "?";
}

Diag *diag_create(Arena *arena) {
    Diag *d = (Diag *)arena_calloc(arena, sizeof(Diag));
    d->arena = arena;
    return d;
}

static void diag_append(Diag *d, DiagKind kind, Loc loc, const char *fmt, va_list ap) {
    if (kind == DIAG_ERROR && d->errors >= ZAG_MAX_ERRORS) {
        d->errors_capped = 1;
        return;
    }
    char msg[2048];
    int n = vsnprintf(msg, sizeof msg, fmt, ap);
    if (n < 0) return;
    DiagEntry e;
    memset(&e, 0, sizeof e);
    e.kind = kind;
    e.loc = loc;
    e.msg = arena_strndup(d->arena, msg, (size_t)n);
    d->items = (DiagEntry *)arena_resize(d->arena, d->items,
                                         d->count * sizeof(DiagEntry),
                                         (d->count + 1) * sizeof(DiagEntry));
    d->items[d->count++] = e;
    if (kind == DIAG_ERROR) d->errors++;
    if (kind == DIAG_WARNING) d->warnings++;
}

void diag_error(Diag *d, Loc loc, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    diag_append(d, DIAG_ERROR, loc, fmt, ap);
    va_end(ap);
}

void diag_error_file(Diag *d, const char *file, int line, int col, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    diag_append(d, DIAG_ERROR, loc_make(file, line, col), fmt, ap);
    va_end(ap);
}

void diag_warn(Diag *d, Loc loc, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    diag_append(d, DIAG_WARNING, loc, fmt, ap);
    va_end(ap);
}

void diag_note(Diag *d, Loc loc, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    diag_append(d, DIAG_NOTE, loc, fmt, ap);
    va_end(ap);
}

void diag_hint(Diag *d, const char *fmt, ...) {
    if (d->count == 0) return;
    char msg[1024];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    d->items[d->count - 1].hint = arena_strndup(d->arena, msg, (size_t)n);
}

bool diag_has_errors(const Diag *d) { return d->errors > 0; }
int  diag_error_count(const Diag *d) { return d->errors; }

void diag_emit(Diag *d, FILE *out) {
    for (size_t i = 0; i < d->count; i++) {
        DiagEntry *e = &d->items[i];
        if (e->loc.file && e->loc.file[0])
            fprintf(out, "%s:%d:%d: %s: %s\n", e->loc.file, e->loc.line, e->loc.col,
                    diag_kind_name(e->kind), e->msg);
        else
            fprintf(out, "zag: %s: %s\n", diag_kind_name(e->kind), e->msg);
        if (e->hint)
            fprintf(out, "  hint: %s\n", e->hint);
    }
    if (d->errors_capped)
        fprintf(out, "zag: too many errors emitted (limit %d); stopping\n", ZAG_MAX_ERRORS);
}
