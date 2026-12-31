/* lexer.h - tokenizer for Zag source files. */
#ifndef ZAG_LEXER_H
#define ZAG_LEXER_H

#include "../common/common.h"
#include "../diagnostics/diag.h"

typedef enum {
    TOK_EOF = 0,

    /* literals */
    TOK_IDENT,
    TOK_INT,
    TOK_FLOAT,
    TOK_STRING,

    /* keywords */
    TOK_KW_FN, TOK_KW_LET, TOK_KW_MUT, TOK_KW_STRUCT, TOK_KW_RETURN,
    TOK_KW_IF, TOK_KW_ELSE, TOK_KW_WHILE, TOK_KW_FOR, TOK_KW_IN,
    TOK_KW_BREAK, TOK_KW_CONTINUE, TOK_KW_DEFER, TOK_KW_UNSAFE,
    TOK_KW_IMPORT, TOK_KW_AS, TOK_KW_EXTERN,
    TOK_KW_TRUE, TOK_KW_FALSE,

    /* punctuation / operators */
    TOK_LPAREN, TOK_RPAREN, TOK_LBRACE, TOK_RBRACE, TOK_LBRACKET, TOK_RBRACKET,
    TOK_COMMA, TOK_SEMI, TOK_COLON,
    TOK_ARROW,        /* -> */
    TOK_DOT,          /* . */
    TOK_DOTDOT,       /* .. */
    TOK_AMPERSAND,    /* & */
    TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH, TOK_PERCENT,
    TOK_EQ,           /* = */
    TOK_EQEQ, TOK_NE, TOK_LT, TOK_GT, TOK_LE, TOK_GE,
    TOK_ANDAND, TOK_OROR, TOK_BANG,
    TOK_PIPE, TOK_CARET, TOK_TILDE,
    TOK_SHL, TOK_SHR,
    TOK_PLUSEQ, TOK_MINUSEQ, TOK_STAREQ, TOK_SLASHEQ, TOK_PERCENTEQ,

    TOK_INVALID,      /* unrecognized character */
} TokKind;

/* 40 bytes: token lists of large files are created and discarded per module,
 * and every push copies one token, so the size is part of the hot path.
 * For TOK_STRING, `text_len` holds the decoded byte length and `v.sval`
 * points at the decoded bytes; for other kinds `text_len` is the source
 * slice length. */
typedef struct {
    const char *text;      /* slice of the source (arena-owned source buffer) */
    Loc loc;
    uint32_t text_len;
    TokKind kind;
    union {
        uint64_t ival;                                   /* TOK_INT */
        double fval;                                     /* TOK_FLOAT */
        char *sval;                                      /* TOK_STRING decoded */
    } v;
} Token;

typedef struct {
    Token *toks;
    size_t count;
    size_t cap;
} TokList;

/* Tokenizes `src` (of `len` bytes, NUL-terminated) as file `filename`.
 * Returns the token list (always terminated by TOK_EOF) allocated from
 * `arena`; errors are reported through `diag`. */
TokList *lex_source(Arena *arena, const char *filename, const char *src, size_t len, Diag *diag);

const char *tok_kind_name(TokKind k);

#endif /* ZAG_LEXER_H */
