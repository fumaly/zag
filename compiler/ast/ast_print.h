/* ast_print.h - canonical source formatting from the AST (used by `zag fmt`). */
#ifndef ZAG_AST_PRINT_H
#define ZAG_AST_PRINT_H

#include "ast.h"

/* Renders the program back to canonical Zag source text (arena-owned). */
char *ast_print_program(Arena *arena, Program *prog);

#endif /* ZAG_AST_PRINT_H */
