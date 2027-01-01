/* lexer.c - tokenizer for Zag source files.
 *
 * Source is UTF-8. Identifiers are ASCII ([_A-Za-z][_A-Za-z0-9]*);
 * multi-byte UTF-8 sequences are allowed inside string literals and
 * comments and rejected as standalone tokens with a diagnostic.
 * Comments: line comments (//) and block comments (not nested).
 */
#include "lexer.h"

typedef struct {
    const char *src;
    size_t len;
    size_t pos;
    const char *file;
    int line;
    size_t line_start;   /* offset of the first byte of the current line */
    Arena *arena;
    Diag *diag;
} Lexer;

static char peek(Lexer *lx) { return lx->pos < lx->len ? lx->src[lx->pos] : '\0'; }
static char peek2(Lexer *lx) { return lx->pos + 1 < lx->len ? lx->src[lx->pos + 1] : '\0'; }
static bool at_end(Lexer *lx) { return lx->pos >= lx->len; }

/* Columns are derived from the byte offset instead of maintained per
 * character: only token starts and diagnostics need them, while a large
 * source has tens of millions of characters. */
static char advance(Lexer *lx) {
    char c = lx->src[lx->pos++];
    if (c == '\n') { lx->line++; lx->line_start = lx->pos; }
    return c;
}

static Loc here(Lexer *lx) {
    return loc_make(lx->file, lx->line, (int)(lx->pos - lx->line_start + 1));
}
static Loc prev_loc(Lexer *lx) {
    /* location of the last consumed character */
    size_t p = lx->pos ? lx->pos - 1 : 0;
    int col = p >= lx->line_start ? (int)(p - lx->line_start + 1) : 1;
    return loc_make(lx->file, lx->line, col);
}

/* Reserves room for `want` tokens so a file does not pay for repeated
 * doubling-and-copy: one allocation, no copies. */
static void toklist_reserve(TokList *out, Arena *arena, size_t want) {
    if (want <= out->cap) return;
    size_t ncap = out->cap ? out->cap : 128;
    while (ncap < want) ncap *= 2;
    Token *nt = (Token *)arena_alloc(arena, ncap * sizeof(Token));
    if (out->count) memcpy(nt, out->toks, out->count * sizeof(Token));
    out->toks = nt;
    out->cap = ncap;
}

/* Token list growth is arena-based, amortized doubling. The token is passed
 * by pointer: passing it by value copied 48 bytes on the call and again on
 * the store, which showed up as ~10% of a cold check. */
static inline void toklist_push(TokList *out, Arena *arena, const Token *t) {
    if (out->count == out->cap) {
        size_t ncap = out->cap ? out->cap * 2 : 128;
        Token *nt = (Token *)arena_alloc(arena, ncap * sizeof(Token));
        if (out->count) memcpy(nt, out->toks, out->count * sizeof(Token));
        out->toks = nt;
        out->cap = ncap;
    }
    out->toks[out->count++] = *t;
}

/* Keywords are matched by length first: a linear scan over the table ran
 * 19 string comparisons for every identifier in the input. */
static TokKind keyword_kind(const char *s, size_t n) {
    switch (n) {
    case 2:
        if (!memcmp(s, "fn", 2)) return TOK_KW_FN;
        if (!memcmp(s, "if", 2)) return TOK_KW_IF;
        if (!memcmp(s, "in", 2)) return TOK_KW_IN;
        if (!memcmp(s, "as", 2)) return TOK_KW_AS;
        break;
    case 3:
        if (!memcmp(s, "let", 3)) return TOK_KW_LET;
        if (!memcmp(s, "mut", 3)) return TOK_KW_MUT;
        if (!memcmp(s, "for", 3)) return TOK_KW_FOR;
        break;
    case 4:
        if (!memcmp(s, "else", 4)) return TOK_KW_ELSE;
        if (!memcmp(s, "true", 4)) return TOK_KW_TRUE;
        break;
    case 5:
        if (!memcmp(s, "while", 5)) return TOK_KW_WHILE;
        if (!memcmp(s, "break", 5)) return TOK_KW_BREAK;
        if (!memcmp(s, "defer", 5)) return TOK_KW_DEFER;
        if (!memcmp(s, "false", 5)) return TOK_KW_FALSE;
        break;
    case 6:
        if (!memcmp(s, "struct", 6)) return TOK_KW_STRUCT;
        if (!memcmp(s, "return", 6)) return TOK_KW_RETURN;
        if (!memcmp(s, "unsafe", 6)) return TOK_KW_UNSAFE;
        if (!memcmp(s, "import", 6)) return TOK_KW_IMPORT;
        if (!memcmp(s, "extern", 6)) return TOK_KW_EXTERN;
        break;
    case 8:
        if (!memcmp(s, "continue", 8)) return TOK_KW_CONTINUE;
        break;
    default:
        break;
    }
    return TOK_IDENT;
}

/* Character classes as a 256-entry table: the lexer tests one of these per
 * input byte, and the table turns four comparisons into one load. */
enum { CC_SPACE = 1, CC_DIGIT = 2, CC_IDENT_START = 4, CC_IDENT = 8, CC_HEX = 16 };
static unsigned char CC[256];
static bool cc_ready = false;

static void cc_init(void) {
    if (cc_ready) return;
    for (int c = 0; c < 256; c++) {
        unsigned char f = 0;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f')
            f |= CC_SPACE;
        if (c >= '0' && c <= '9') f |= CC_DIGIT | CC_IDENT | CC_HEX;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')
            f |= CC_IDENT_START | CC_IDENT;
        if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) f |= CC_HEX;
        CC[c] = f;
    }
    cc_ready = true;
}

static bool is_ident_start(char c) { return (CC[(unsigned char)c] & CC_IDENT_START) != 0; }
static bool is_ident_char(char c) { return (CC[(unsigned char)c] & CC_IDENT) != 0; }
static bool is_digit(char c) { return (CC[(unsigned char)c] & CC_DIGIT) != 0; }

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Skips whitespace, line comments and block comments in one tight loop over
 * the raw buffer. The character-at-a-time peek/advance path cost four bounds
 * checks and a branch per space, which showed up as the largest single item
 * in cold-check profiles. */
static void skip_trivia(Lexer *lx) {
    const char *s = lx->src;
    size_t n = lx->len, i = lx->pos;
    int line = lx->line;
    size_t line_start = lx->line_start;
    for (;;) {
        while (i < n) {
            char c = s[i];
            if (c == ' ') { i++; }
            else if (c == '\n') { i++; line++; line_start = i; }
            else if (c == '\t' || c == '\r' || c == '\v' || c == '\f') { i++; }
            else break;
        }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') {
            i += 2;
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2;
            bool closed = false;
            while (i < n) {
                if (i + 1 < n && s[i] == '*' && s[i + 1] == '/') {
                    i += 2; closed = true; break;
                }
                if (s[i] == '\n') { i++; line++; line_start = i; }
                else i++;
            }
            lx->pos = i; lx->line = line; lx->line_start = line_start;
            if (!closed) {
                diag_error(lx->diag, prev_loc(lx), "unterminated block comment");
                return;
            }
            continue;
        }
        break;
    }
    lx->pos = i;
    lx->line = line;
    lx->line_start = line_start;
}


static void lex_number(Lexer *lx, TokList *out) {
    Loc start = prev_loc(lx);
    const char *begin = &lx->src[lx->pos - 1];
    bool is_float = false;
    int base = 10;

    if (peek(lx) == 'x' || peek(lx) == 'X') {
        base = 16;
        advance(lx);
    } else if (peek(lx) == 'b' || peek(lx) == 'B') {
        base = 2;
        advance(lx);
    } else if (peek(lx) == 'o' || peek(lx) == 'O') {
        base = 8;
        advance(lx);
    }

    /* Digits with underscore separators. The value is accumulated while scanning;
 * strtoull into a scratch buffer cost more than the rest of the literal
 * handling together (44 k literals took 5.6 M instructions). */
    /* the caller already consumed the first character (a digit, or '.' when
     * the literal starts with '.') */
    uint64_t value = 0;
    size_t ndigits = is_digit(begin[0]) ? 1 : 0;
    bool overflow = false;
    bool stopped = false;
    if (ndigits) value = (uint64_t)(begin[0] - '0');
    for (;;) {
        char c = peek(lx);
        int d;
        if (is_digit(c)) d = c - '0';
        else if (base == 16 && (d = hexval(c)) >= 0) { /* hex letter */ }
        else if (c == '_') { advance(lx); continue; }
        else break;
        if (d < base && !stopped) {
            if (value > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) overflow = true;
            else value = value * (uint64_t)base + (uint64_t)d;
        } else {
            stopped = true;   /* same as strtoull: stop at the first bad digit */
        }
        ndigits++;
        advance(lx);
    }

    if (base == 10) {
        if (peek(lx) == '.' && is_digit(peek2(lx))) {
            is_float = true;
            advance(lx); /* '.' */
            while (is_digit(peek(lx)) || peek(lx) == '_') advance(lx);
        }
        if ((peek(lx) == 'e' || peek(lx) == 'E')) {
            char c1 = peek2(lx);
            if (is_digit(c1) || ((c1 == '+' || c1 == '-') && is_digit(lx->src[lx->pos + 2 < lx->len ? lx->pos + 2 : lx->pos]))) {
                is_float = true;
                advance(lx); /* e */
                if (peek(lx) == '+' || peek(lx) == '-') advance(lx);
                while (is_digit(peek(lx)) || peek(lx) == '_') advance(lx);
            }
        }
    } else {
        if (peek(lx) == '.' || peek(lx) == 'e' || peek(lx) == 'E')
            diag_error(lx->diag, here(lx),
                       "fractional or exponent literals are only supported in base 10");
    }

    const char *end = &lx->src[lx->pos];
    size_t nlen = (size_t)(end - begin);

    Token t;
    t.loc = start;
    t.text = begin;
    t.text_len = (uint32_t)nlen;
    t.v.ival = 0;

    if (ndigits == 0 && base != 10) {
        diag_error(lx->diag, start, "numeric literal has no digits after the base prefix");
        t.kind = TOK_INVALID;
        toklist_push(out, lx->arena, &t);
        return;
    }

    if (is_float) {
        /* floats still go through strtod, but with underscores stripped */
        StrBuf digits; sb_init(&digits, lx->arena);
        for (size_t i = 0; i < nlen; i++)
            if (begin[i] != '_') sb_putc(&digits, begin[i]);
        t.kind = TOK_FLOAT;
        t.v.fval = strtod(sb_cstr(&digits), NULL);
    } else {
        t.kind = TOK_INT;
        t.v.ival = value;
        if (overflow) {
            diag_warn(lx->diag, start, "integer literal does not fit in 64 bits and will wrap");
        }
    }
    toklist_push(out, lx->arena, &t);
}

static void lex_string(Lexer *lx, TokList *out) {
    Loc start = prev_loc(lx); /* the opening quote was consumed by the caller */
    size_t quote_pos = lx->pos - 1;
    StrBuf sb; sb_init(&sb, lx->arena);
    for (;;) {
        char c = peek(lx);
        if (c == '\0' || at_end(lx)) {
            diag_error(lx->diag, prev_loc(lx), "unterminated string literal");
            break;
        }
        if (c == '\n') {
            diag_error(lx->diag, prev_loc(lx), "unterminated string literal (newline before closing quote)");
            break;
        }
        advance(lx);
        if (c == '"') break;
        if (c == '\\') {
            char e = peek(lx);
            advance(lx);
            switch (e) {
            case 'n': sb_putc(&sb, '\n'); break;
            case 't': sb_putc(&sb, '\t'); break;
            case 'r': sb_putc(&sb, '\r'); break;
            case '0': sb_putc(&sb, '\0'); break;
            case '\\': sb_putc(&sb, '\\'); break;
            case '"': sb_putc(&sb, '"'); break;
            case '\'': sb_putc(&sb, '\''); break;
            case 'x': {
                int h1 = hexval(peek(lx)); advance(lx);
                int h2 = hexval(peek(lx)); advance(lx);
                if (h1 < 0 || h2 < 0) {
                    diag_error(lx->diag, prev_loc(lx), "invalid \\x escape: expected two hexadecimal digits");
                } else {
                    sb_putc(&sb, (char)((h1 << 4) | h2));
                }
                break;
            }
            case '\0':
                diag_error(lx->diag, prev_loc(lx), "unterminated escape sequence at end of file");
                return;
            default:
                diag_error(lx->diag, prev_loc(lx), "unknown escape sequence '\\%c' (supported: \\n \\t \\r \\0 \\xHH \\\\ \\\" \\'", e);
                break;
            }
        } else {
            sb_putc(&sb, c);
        }
    }
    Token t;
    t.kind = TOK_STRING;
    t.loc = start;
    sb_cstr(&sb);             /* NUL-terminate; the arena keeps the buffer */
    t.v.sval = sb.data ? sb.data : (char *)"";
    t.text_len = (uint32_t)sb.len;
    /* Keep the raw source slice (including quotes) so tools can compare
     * tokens without re-scanning; `text_len` stays the decoded length. */
    t.text = &lx->src[quote_pos];
    toklist_push(out, lx->arena, &t);
}

TokList *lex_source(Arena *arena, const char *filename, const char *src, size_t len, Diag *diag) {
    cc_init();
    Lexer *lx = (Lexer *)arena_calloc(arena, sizeof(Lexer));
    lx->src = src;
    lx->len = len;
    lx->pos = 0;
    lx->file = filename;
    lx->line = 1;
    lx->line_start = 0;
    lx->arena = arena;
    lx->diag = diag;

    TokList *out = (TokList *)arena_calloc(arena, sizeof(TokList));
    /* Zag averages well under one token per four source bytes; sizing the
     * list once avoids the doubling copies of a whole file. */
    toklist_reserve(out, arena, len / 4 + 8);

    for (;;) {
        skip_trivia(lx);

        if (at_end(lx)) {
            Token t;
            t.loc = here(lx);
            t.text = NULL;
            t.text_len = 0;
            t.kind = TOK_EOF;
            t.v.ival = 0;
            toklist_push(out, arena, &t);
            break;
        }

        char c = peek(lx);
        Loc start = here(lx);

        if (is_ident_start(c)) {
            size_t bidx = lx->pos;
            while (lx->pos < lx->len && is_ident_char(lx->src[lx->pos])) lx->pos++;
            const char *begin = &lx->src[bidx];
            size_t nlen = lx->pos - bidx;

            Token t;
            t.loc = start;
            t.text = begin;
            t.text_len = (uint32_t)nlen;
            t.kind = keyword_kind(begin, nlen);
            t.v.ival = 0;
            toklist_push(out, arena, &t);
            continue;
        }

        if (is_digit(c) || (c == '.' && is_digit(peek2(lx)))) {
            advance(lx);
            lex_number(lx, out);
            continue;
        }

        if (c == '"') {
            advance(lx);
            lex_string(lx, out);
            continue;
        }

        Token t;
        t.loc = start;
        t.text = NULL;
        t.text_len = 0;
        t.v.ival = 0;
        t.kind = TOK_INVALID;
        size_t tok_start = lx->pos;

        switch (c) {
        case '(': advance(lx); t.kind = TOK_LPAREN; break;
        case ')': advance(lx); t.kind = TOK_RPAREN; break;
        case '{': advance(lx); t.kind = TOK_LBRACE; break;
        case '}': advance(lx); t.kind = TOK_RBRACE; break;
        case '[': advance(lx); t.kind = TOK_LBRACKET; break;
        case ']': advance(lx); t.kind = TOK_RBRACKET; break;
        case ',': advance(lx); t.kind = TOK_COMMA; break;
        case ';': advance(lx); t.kind = TOK_SEMI; break;
        case ':': advance(lx); t.kind = TOK_COLON; break;
        case '.':
            advance(lx);
            if (peek(lx) == '.') { advance(lx); t.kind = TOK_DOTDOT; }
            else t.kind = TOK_DOT;
            break;
        case '+':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_PLUSEQ; }
            else t.kind = TOK_PLUS;
            break;
        case '-':
            advance(lx);
            if (peek(lx) == '>') { advance(lx); t.kind = TOK_ARROW; }
            else if (peek(lx) == '=') { advance(lx); t.kind = TOK_MINUSEQ; }
            else t.kind = TOK_MINUS;
            break;
        case '*':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_STAREQ; }
            else t.kind = TOK_STAR;
            break;
        case '/':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_SLASHEQ; }
            else t.kind = TOK_SLASH;
            break;
        case '%':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_PERCENTEQ; }
            else t.kind = TOK_PERCENT;
            break;
        case '=':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_EQEQ; }
            else t.kind = TOK_EQ;
            break;
        case '!':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_NE; }
            else t.kind = TOK_BANG;
            break;
        case '<':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_LE; }
            else if (peek(lx) == '<') { advance(lx); t.kind = TOK_SHL; }
            else t.kind = TOK_LT;
            break;
        case '>':
            advance(lx);
            if (peek(lx) == '=') { advance(lx); t.kind = TOK_GE; }
            else if (peek(lx) == '>') { advance(lx); t.kind = TOK_SHR; }
            else t.kind = TOK_GT;
            break;
        case '&':
            advance(lx);
            if (peek(lx) == '&') { advance(lx); t.kind = TOK_ANDAND; }
            else t.kind = TOK_AMPERSAND;
            break;
        case '|':
            advance(lx);
            if (peek(lx) == '|') { advance(lx); t.kind = TOK_OROR; }
            else t.kind = TOK_PIPE;
            break;
        case '^': advance(lx); t.kind = TOK_CARET; break;
        case '~': advance(lx); t.kind = TOK_TILDE; break;
        default: {
            /* multi-byte UTF-8 or unrecognized ASCII */
            unsigned char u = (unsigned char)c;
            if (u >= 0x80) {
                diag_error(diag, start,
                           "non-ASCII character outside of a string literal or comment is not a valid token");
                advance(lx);
            } else {
                diag_error(diag, start, "invalid character '%c' (0x%02x)", c, u);
                advance(lx);
            }
            continue; /* skip invalid token */
        }
        }
        t.text = &lx->src[tok_start];
        t.text_len = (uint32_t)(lx->pos - tok_start);
        toklist_push(out, arena, &t);
    }
    return out;
}

const char *tok_kind_name(TokKind k) {
    switch (k) {
    case TOK_EOF: return "end of file";
    case TOK_IDENT: return "identifier";
    case TOK_INT: return "integer literal";
    case TOK_FLOAT: return "float literal";
    case TOK_STRING: return "string literal";
    case TOK_KW_FN: return "'fn'";
    case TOK_KW_LET: return "'let'";
    case TOK_KW_MUT: return "'mut'";
    case TOK_KW_STRUCT: return "'struct'";
    case TOK_KW_RETURN: return "'return'";
    case TOK_KW_IF: return "'if'";
    case TOK_KW_ELSE: return "'else'";
    case TOK_KW_WHILE: return "'while'";
    case TOK_KW_FOR: return "'for'";
    case TOK_KW_IN: return "'in'";
    case TOK_KW_BREAK: return "'break'";
    case TOK_KW_CONTINUE: return "'continue'";
    case TOK_KW_DEFER: return "'defer'";
    case TOK_KW_UNSAFE: return "'unsafe'";
    case TOK_KW_IMPORT: return "'import'";
    case TOK_KW_AS: return "'as'";
    case TOK_KW_EXTERN: return "'extern'";
    case TOK_KW_TRUE: return "'true'";
    case TOK_KW_FALSE: return "'false'";
    case TOK_LPAREN: return "'('";
    case TOK_RPAREN: return "')'";
    case TOK_LBRACE: return "'{'";
    case TOK_RBRACE: return "'}'";
    case TOK_LBRACKET: return "'['";
    case TOK_RBRACKET: return "']'";
    case TOK_COMMA: return "','";
    case TOK_SEMI: return "';'";
    case TOK_COLON: return "':'";
    case TOK_ARROW: return "'->'";
    case TOK_DOT: return "'.'";
    case TOK_DOTDOT: return "'..'";
    case TOK_AMPERSAND: return "'&'";
    case TOK_PLUS: return "'+'";
    case TOK_MINUS: return "'-'";
    case TOK_STAR: return "'*'";
    case TOK_SLASH: return "'/'";
    case TOK_PERCENT: return "'%'";
    case TOK_EQ: return "'='";
    case TOK_EQEQ: return "'=='";
    case TOK_NE: return "'!='";
    case TOK_LT: return "'<'";
    case TOK_GT: return "'>'";
    case TOK_LE: return "'<='";
    case TOK_GE: return "'>='";
    case TOK_ANDAND: return "'&&'";
    case TOK_OROR: return "'||'";
    case TOK_BANG: return "'!'";
    case TOK_PIPE: return "'|'";
    case TOK_CARET: return "'^'";
    case TOK_TILDE: return "'~'";
    case TOK_SHL: return "'<<'";
    case TOK_SHR: return "'>>'";
    case TOK_PLUSEQ: return "'+='";
    case TOK_MINUSEQ: return "'-='";
    case TOK_STAREQ: return "'*='";
    case TOK_SLASHEQ: return "'/='";
    case TOK_PERCENTEQ: return "'%='";
    case TOK_INVALID: return "invalid token";
    }
    return "?";
}
