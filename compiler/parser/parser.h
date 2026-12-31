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

#endif /* ZAG_PARSER_H */
