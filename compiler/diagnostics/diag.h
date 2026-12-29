/* diag.h - diagnostics (errors, warnings, notes) with source locations. */
#ifndef ZAG_DIAG_H
#define ZAG_DIAG_H

#include "../common/common.h"

#define ZAG_MAX_ERRORS 64

typedef enum {
    DIAG_ERROR,
    DIAG_WARNING,
    DIAG_NOTE,
} DiagKind;

typedef struct {
    DiagKind kind;
    Loc loc;              /* file/line/col; may be zero for compiler-level messages */
    char *msg;            /* arena-owned */
    char *hint;           /* optional arena-owned suggestion, shown as a note */
} DiagEntry;

typedef struct {
    DiagEntry *items;
    size_t count;
    size_t cap;
    Arena *arena;
    int errors;
    int warnings;
    int errors_capped;    /* set when too many errors were produced */
    const char *current_file; /* used to render file-less entries */
} Diag;

Diag *diag_create(Arena *arena);
void diag_error(Diag *d, Loc loc, const char *fmt, ...);
void diag_error_file(Diag *d, const char *file, int line, int col, const char *fmt, ...);
void diag_warn(Diag *d, Loc loc, const char *fmt, ...);
void diag_note(Diag *d, Loc loc, const char *fmt, ...);
void diag_hint(Diag *d, const char *fmt, ...);   /* attach hint to last entry */
/* Record an already-formatted entry (used to replay cached diagnostics). */
void diag_record(Diag *d, DiagKind kind, Loc loc, const char *msg, const char *hint);
/* Copy the entries added since `start` into an arena (cached diagnostics). */
DiagEntry *diag_snapshot_since(Diag *d, size_t start, size_t *out_count);
bool diag_has_errors(const Diag *d);
int  diag_error_count(const Diag *d);
void diag_emit(Diag *d, FILE *out);              /* print all diagnostics */
void diag_reset(Diag *d);                        /* drop entries and counters */
const char *diag_kind_name(DiagKind k);

#endif /* ZAG_DIAG_H */
