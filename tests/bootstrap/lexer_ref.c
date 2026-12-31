/* Reference token dumper for differential lexer testing (Stage 0 C lexer). */
#include "common/common.h"
#include "lexer/lexer.h"
#include "diagnostics/diag.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static size_t offset_of(const char *src, size_t len, int line, int col) {
    size_t off = 0;
    int ln = 1;
    while (ln < line && off < len) {
        if (src[off] == '\n') ln++;
        off++;
    }
    if (off + (size_t)(col > 0 ? col - 1 : 0) > len) return len;
    return off + (size_t)(col > 0 ? col - 1 : 0);
}

static size_t raw_len(const char *src, size_t len, size_t off, TokKind kind) {
    if (kind != TOK_STRING || off >= len) return 0;
    size_t i = off + 1;
    while (i < len) {
        if (src[i] == '\n') break;
        if (src[i] == '\\' && i + 1 < len) { i += 2; continue; }
        if (src[i] == '"') { i++; break; }
        i++;
    }
    return i - off;
}

static int diag_code(const char *msg) {
    if (!msg) return 99;
    if (strstr(msg, "unterminated block comment")) return 1;
    if (strstr(msg, "newline before closing quote")) return 3;
    if (strstr(msg, "unterminated string literal")) return 2;
    if (strstr(msg, "invalid \\x escape")) return 4;
    if (strstr(msg, "unterminated escape sequence")) return 5;
    if (strstr(msg, "unknown escape sequence")) return 6;
    if (strstr(msg, "no digits after the base prefix")) return 7;
    if (strstr(msg, "fractional or exponent")) return 8;
    if (strstr(msg, "does not fit in 64 bits")) return 9;
    if (strstr(msg, "non-ASCII character")) return 11;
    if (strstr(msg, "invalid character")) return 10;
    return 99;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s file.zag\n", argv[0]);
        return 2;
    }
#ifdef _WIN32
    /* Match the Zag runtime, which writes bytes without CRLF translation. */
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    Arena *arena = arena_create();
    char *src = NULL;
    size_t len = 0;
    if (read_entire_file(arena, argv[1], &src, &len) != 0) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    Diag *diag = diag_create(arena);
    TokList *toks = lex_source(arena, argv[1], src, len, diag);

    for (size_t i = 0; i < toks->count; i++) {
        Token *t = &toks->toks[i];
        size_t off = offset_of(src, len, t->loc.line, t->loc.col);
        size_t tl;
        if (t->text) tl = t->kind == TOK_STRING
            ? raw_len(src, len, off, t->kind) : t->text_len;
        else tl = 0;
        if (off > len) off = len;
        if (off + tl > len) tl = len - off;
        printf("%d\n%d\n%d\n%zu\n", (int)t->kind, t->loc.line, t->loc.col, tl);
        if (tl) fwrite(t->text ? t->text : src + off, 1, tl, stdout);
        fputc('\n', stdout);
    }
    for (size_t i = 0; i < diag->count; i++) {
        DiagEntry *e = &diag->items[i];
        printf("%d\n%d\n%d\n0\n\n", 100 + diag_code(e->msg), e->loc.line, e->loc.col);
    }
    arena_destroy(arena);
    return 0;
}
