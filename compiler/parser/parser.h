/* parser.h - recursive-descent parser for Zag. */
#ifndef ZAG_PARSER_H
#define ZAG_PARSER_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../lexer/lexer.h"
#include "../ast/ast.h"
#include "../types/types.h"

/* Parses the token list into a Program. */
Program *parse_tokens(Arena *arena, TokList *toks, const char *filename,
                      const char *module_name, Diag *diag);

/* Same, but statements and expressions are allocated from `body`, which the
 * caller may release once the bodies have been checked. Declarations (and the
 * types they name) always live in `arena` because the semantic tables keep
 * pointing at them for the whole compilation. */
Program *parse_tokens_into(Arena *arena, Arena *body, TokList *toks,
                          const char *filename, const char *module_name,
                          Diag *diag);

/* Two-phase parsing.
 *
 * `parse_tokens_headers` parses the whole file but stops at each function body,
 * recording the index of the body's opening '{' in `FnDecl.body_tok`. The
 * resulting program holds signatures only, so a whole project's declarations
 * fit in memory at once without any statement or expression nodes.
 *
 * `parse_fn_body` later parses one body from the same token stream into a
 * temporary arena. Identifiers are interned in `decl_arena` (the arena the
 * header pass used) so that a body sees the same interned names as the
 * declarations. The body arena may be released as soon as the body has been
 * checked, which keeps peak memory at one module's bodies instead of the whole
 * project's. */
Program *parse_tokens_headers(Arena *arena, TokList *toks, const char *filename,
                             const char *module_name, Diag *diag);
bool parse_fn_body(Arena *decl_arena, Arena *body, TokList *toks, FnDecl *fd,
                   const char *filename, const char *module_name, Diag *diag);

#endif /* ZAG_PARSER_H */
