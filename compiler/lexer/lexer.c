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
    int line, col;
    Arena *arena;
    Diag *diag;
} Lexer;

static char peek(Lexer *lx) { return lx->pos < lx->len ? lx->src[lx->pos] : '\0'; }
static char peek2(Lexer *lx) { return lx->pos + 1 < lx->len ? lx->src[lx->pos + 1] : '\0'; }
static bool at_end(Lexer *lx) { return lx->pos >= lx->len; }

static char advance(Lexer *lx) {
    char c = lx->src[lx->pos++];
    if (c == '\n') { lx->line++; lx->col = 1; } else { lx->col++; }
    return c;
}

static bool match(Lexer *lx, char c) {
    if (peek(lx) == c) { advance(lx); return true; }
    return false;
}

static Loc here(Lexer *lx) { return loc_make(lx->file, lx->line, lx->col); }
static Loc prev_loc(Lexer *lx) {
    /* location of the last consumed character */
    int col = lx->col - 1;
    if (col < 1) col = 1;
    return loc_make(lx->file, lx->line, col);
}

/* token list growth is arena-based, amortized doubling */
static void toklist_push(TokList *out, Arena *arena, Token t) {
    if (out->count == out->cap) {
        size_t ncap = out->cap ? out->cap * 2 : 128;
        Token *nt = (Token *)arena_alloc(arena, ncap * sizeof(Token));
        if (out->count) memcpy(nt, out->toks, out->count * sizeof(Token));
        out->toks = nt;
        out->cap = ncap;
    }
    out->toks[out->count++] = t;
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

static bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void skip_block_comment(Lexer *lx) {
    /* consumed the opening "/ *" already */
    for (;;) {
        if (at_end(lx)) {
            diag_error(lx->diag, prev_loc(lx), "unterminated block comment");
            return;
        }
        char c = advance(lx);
        if (c == '*' && match(lx, '/')) return;
        if (c == '/' && peek(lx) == '*') {
            diag_warn(lx->diag, prev_loc(lx),
                      "block comments in Zag do not nest; '/*' inside a comment is literal");
            continue;
        }
    }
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

    /* digits with underscore separators */
    for (;;) {
        char c = peek(lx);
        if (is_digit(c)) { advance(lx); continue; }
        if (base == 16 && hexval(c) >= 0) { advance(lx); continue; }
        if (c == '_') { advance(lx); continue; }
        break;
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
    memset(&t, 0, sizeof t);
    t.loc = start;
    t.text = begin;
    t.text_len = nlen;

    /* build a clean digit string (strip underscores and base prefixes:
     * strtoull understands 0x but not 0b/0o) */
    StrBuf digits; sb_init(&digits, lx->arena);
    size_t skip = 0;
    if (nlen >= 2 && begin[0] == '0' &&
        (begin[1] == 'x' || begin[1] == 'X' || begin[1] == 'b' || begin[1] == 'B' ||
         begin[1] == 'o' || begin[1] == 'O'))
        skip = 2;
    for (size_t i = skip; i < nlen; i++) {
        if (begin[i] != '_') sb_putc(&digits, begin[i]);
    }
    if (sb_cstr(&digits)[0] == '\0' && base != 10) {
        diag_error(lx->diag, start, "numeric literal has no digits after the base prefix");
        t.kind = TOK_INVALID;
        toklist_push(out, lx->arena, t);
        return;
    }

    if (is_float) {
        t.kind = TOK_FLOAT;
        t.fval = strtod(sb_cstr(&digits), NULL);
    } else {
        t.kind = TOK_INT;
        errno = 0;
        char *endp = NULL;
        unsigned long long v = strtoull(sb_cstr(&digits), &endp, base);
        t.ival = (uint64_t)v;
        if (errno == ERANGE) {
            diag_warn(lx->diag, start, "integer literal does not fit in 64 bits and will wrap");
        }
    }
    toklist_push(out, lx->arena, t);
}

static void lex_string(Lexer *lx, TokList *out) {
    Loc start = prev_loc(lx); /* the opening quote was consumed by the caller */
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
    memset(&t, 0, sizeof t);
    t.kind = TOK_STRING;
    t.loc = start;
    t.str_val = arena_strdup(lx->arena, sb_cstr(&sb));
    t.str_len = sb.len;
    t.text = &lx->src[start.col > 0 ? 0 : 0];
    t.text_len = 0;
    toklist_push(out, lx->arena, t);
}

TokList *lex_source(Arena *arena, const char *filename, const char *src, size_t len, Diag *diag) {
    Lexer *lx = (Lexer *)arena_calloc(arena, sizeof(Lexer));
    lx->src = src;
    lx->len = len;
    lx->pos = 0;
    lx->file = filename;
    lx->line = 1;
    lx->col = 1;
    lx->arena = arena;
    lx->diag = diag;

    TokList *out = (TokList *)arena_calloc(arena, sizeof(TokList));

    for (;;) {
        /* skip whitespace and comments */
        for (;;) {
            char c = peek(lx);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { advance(lx); continue; }
            if (c == '/' && peek2(lx) == '/') {
                while (!at_end(lx) && peek(lx) != '\n') advance(lx);
                continue;
            }
            if (c == '/' && peek2(lx) == '*') {
                advance(lx); advance(lx);
                skip_block_comment(lx);
                continue;
            }
            break;
        }

        if (at_end(lx)) {
            Token t;
            memset(&t, 0, sizeof t);
            t.kind = TOK_EOF;
            t.loc = here(lx);
            toklist_push(out, arena, t);
            break;
        }

        char c = peek(lx);
        Loc start = here(lx);

        if (is_ident_start(c)) {
            size_t bidx = lx->pos;
            while (lx->pos < lx->len && is_ident_char(lx->src[lx->pos])) lx->pos++;
            const char *begin = &lx->src[bidx];
            size_t nlen = lx->pos - bidx;
            lx->col += (int)nlen;

            Token t;
            memset(&t, 0, sizeof t);
            t.loc = start;
            t.text = begin;
            t.text_len = nlen;
            t.kind = keyword_kind(begin, nlen);
            toklist_push(out, arena, t);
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
        memset(&t, 0, sizeof t);
        t.loc = start;
        t.kind = TOK_INVALID;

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
        toklist_push(out, arena, t);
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
