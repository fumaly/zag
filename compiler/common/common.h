/* common.h - shared utilities for the Zag compiler.
 *
 * Memory strategy: all compiler-side allocations (tokens, AST, symbol tables,
 * ZIR, message strings) come from arena allocators that are destroyed at the
 * end of a compilation. This keeps the compiler leak-free by construction.
 */
#ifndef ZAG_COMMON_H
#define ZAG_COMMON_H

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <direct.h>
#include <io.h>
#define strdup _strdup
#define strtok_r strtok_s
#define access _access
#ifndef X_OK
#define X_OK 0
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#endif

/* ------------------------------------------------------------------ */
/* Arena allocator                                                      */
/* ------------------------------------------------------------------ */

typedef struct ArenaChunk ArenaChunk;
typedef struct Arena {
    ArenaChunk *chunks;   /* linked list of chunks; the head is the active one */
    size_t total;         /* total bytes allocated from the arena */
} Arena;

Arena *arena_create(void);
void arena_destroy(Arena *a);
void *arena_alloc(Arena *a, size_t n);                 /* 16-byte aligned */
void *arena_calloc(Arena *a, size_t n);                /* zeroed memory   */
void *arena_resize(Arena *a, void *old, size_t oldn, size_t newn);
char *arena_memdup(Arena *a, const void *p, size_t n);
char *arena_strdup(Arena *a, const char *s);
char *arena_strndup(Arena *a, const char *s, size_t n);
char *arena_sprintf(Arena *a, const char *fmt, ...);

/* ------------------------------------------------------------------ */
/* Source locations                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *file;   /* borrowed: file name (arena or static) */
    int line;           /* 1-based */
    int col;            /* 1-based */
} Loc;

static inline Loc loc_make(const char *file, int line, int col) {
    Loc l; l.file = file; l.line = line; l.col = col; return l;
}

/* ------------------------------------------------------------------ */
/* Growable string buffer                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    char *data;
    size_t len, cap;
    Arena *arena;
} StrBuf;

void sb_init(StrBuf *sb, Arena *arena);
void sb_putc(StrBuf *sb, char c);
void sb_putn(StrBuf *sb, const char *s, size_t n);
void sb_puts(StrBuf *sb, const char *s);
void sb_printf(StrBuf *sb, const char *fmt, ...);
void sb_clear(StrBuf *sb);
const char *sb_cstr(StrBuf *sb);   /* NUL-terminated view of the buffer */

/* ------------------------------------------------------------------ */
/* Generic growable list of pointers                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    void **items;
    size_t count;
    Arena *arena;
} PtrList;

void ptrlist_init(PtrList *l, Arena *arena);
void ptrlist_push(PtrList *l, void *item);
void *ptrlist_pop(PtrList *l);

/* Typed helper macros. V is a PtrList*. */
#define list_count(V) ((V)->count)
#define list_at(T, V, I) ((T *)(V)->items[(I)])
#define list_first(T, V) ((T *)((V)->count ? (V)->items[0] : NULL))
#define list_last(T, V) ((T *)((V)->count ? (V)->items[(V)->count - 1] : NULL))

/* Iterate: `T **it; list_for(T, list, it) { (*it)->... }` */
#define list_for(T, V, IT) \
    for (T **IT = (T **)((V)->items), **_end_##IT = (T **)((V)->items + (V)->count); \
         IT < _end_##IT; ++IT)

/* ------------------------------------------------------------------ */
/* File IO                                                              */
/* ------------------------------------------------------------------ */

/* Reads an entire file. Returns 0 on success. The buffer is allocated from
 * `arena` and always NUL-terminated (the NUL is not part of `len`). */
int read_entire_file(Arena *arena, const char *path, char **out_data, size_t *out_len);
int write_entire_file(const char *path, const char *data, size_t len);
int file_exists(const char *path);
int dir_exists(const char *path);
int mkdir_p(const char *path);

/* ------------------------------------------------------------------ */
/* Misc string helpers                                                  */
/* ------------------------------------------------------------------ */

bool str_ieq(const char *a, const char *b);          /* identifier equality */
char *path_join(Arena *a, const char *dir, const char *name);

/* system() on Windows handles forward slashes poorly in quoted executable
 * paths, so rewrite separators before running a shell command. */
void cmd_native(char *cmd);
char *path_dirname(Arena *a, const char *path);
const char *path_basename(const char *path);
const char *path_extension(const char *path);        /* "" or ".zag" */
bool str_has_suffix(const char *s, const char *suffix);
int str_replace_all(StrBuf *out, const char *s, const char *from, const char *to);

#endif /* ZAG_COMMON_H */
