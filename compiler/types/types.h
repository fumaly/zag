/* types.h - Zag type representation and utilities. */
#ifndef ZAG_TYPES_H
#define ZAG_TYPES_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../ast/ast.h"   /* StructDecl */

typedef enum {
    TY_VOID,
    TY_BOOL,
    TY_INT,      /* signedness + bits */
    TY_FLOAT,    /* bits: 32 or 64 */
    TY_STR,      /* UTF-8 slice { ptr, len } */
    TY_PTR,      /* pointee + mutability */
    TY_ARRAY,    /* elem + fixed length */
    TY_STRUCT,   /* named struct declaration */
} TypeKind;

struct Type {
    TypeKind kind;
    /* TY_INT */
    bool is_signed;
    int bits;
    /* TY_PTR */
    struct Type *pointee;
    bool ptr_mut;
    /* TY_ARRAY */
    struct Type *elem;
    uint64_t arr_len;
    /* TY_STRUCT */
    StructDecl *sdecl;
    /* parser only: name of an unresolved named type (sdecl == NULL) */
    const char *name_hint;
    Loc loc_hint;            /* where this type was written in source */
};

/* Interned primitive types (singletons). Initialize once via types_init(). */
void types_init(Arena *arena);

Type *ty_void(void);
Type *ty_bool(void);
Type *ty_i8(void);  Type *ty_i16(void); Type *ty_i32(void); Type *ty_i64(void);
Type *ty_u8(void);  Type *ty_u16(void); Type *ty_u32(void); Type *ty_u64(void);
Type *ty_isize(void); Type *ty_usize(void);
Type *ty_f32(void); Type *ty_f64(void);
Type *ty_str(void);

Type *ty_ptr(Arena *arena, Type *pointee, bool is_mut);
Type *ty_array(Arena *arena, Type *elem, uint64_t len);
Type *ty_struct(Arena *arena, StructDecl *sdecl);

/* Parses a type name like "i32", "*mut u8", "[f32; 4]" (no arena needed for
 * primitives; composite types are allocated). Returns NULL with a diagnostic
 * for unknown names. This is used by both the parser and API helpers. */
Type *type_from_name(Arena *arena, const char *name);

/* Structural equality. */
bool type_eq(const Type *a, const Type *b);

/* Printable name (arena-backed scratch buffer; a rotating buffer of 8 is used
 * so several names can be alive at once). */
const char *type_name(const Type *t);

/* Compatibility helpers. */
bool type_is_integer(const Type *t);
bool type_is_float(const Type *t);
bool type_is_numeric(const Type *t);
bool type_is_bool(const Type *t);
bool type_is_str(const Type *t);
bool type_is_void(const Type *t);
bool type_is_ptr(const Type *t);
bool type_is_array(const Type *t);
bool type_is_struct(const Type *t);
bool type_is_assignable(const Type *t);   /* can be stored in a variable */

/* Does `lit` (an integer literal value) fit into integer type `t`? */
bool int_fits(uint64_t v, bool neg, const Type *t);

#endif /* ZAG_TYPES_H */
