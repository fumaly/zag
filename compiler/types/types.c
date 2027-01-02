/* types.c - Zag type representation and utilities. */
#include "types.h"

static Arena *TARENA = NULL;

#define DEF_PRIM(fnname, KIND, EXTRA_INIT)                 \
    static Type *g_##fnname = NULL;                         \
    Type *fnname(void) { return g_##fnname; }              \
    static void init_##fnname(Arena *a) {                  \
        g_##fnname = (Type *)arena_calloc(a, sizeof(Type)); \
        g_##fnname->kind = (KIND);                         \
        EXTRA_INIT                                          \
    }

DEF_PRIM(ty_void,  TY_VOID, {})
DEF_PRIM(ty_bool,  TY_BOOL, {})
DEF_PRIM(ty_i8,    TY_INT,  { g_ty_i8->is_signed = true;  g_ty_i8->bits = 8; })
DEF_PRIM(ty_i16,   TY_INT,  { g_ty_i16->is_signed = true; g_ty_i16->bits = 16; })
DEF_PRIM(ty_i32,   TY_INT,  { g_ty_i32->is_signed = true; g_ty_i32->bits = 32; })
DEF_PRIM(ty_i64,   TY_INT,  { g_ty_i64->is_signed = true; g_ty_i64->bits = 64; })
DEF_PRIM(ty_u8,    TY_INT,  { g_ty_u8->bits = 8; })
DEF_PRIM(ty_u16,   TY_INT,  { g_ty_u16->bits = 16; })
DEF_PRIM(ty_u32,   TY_INT,  { g_ty_u32->bits = 32; })
DEF_PRIM(ty_u64,   TY_INT,  { g_ty_u64->bits = 64; })
DEF_PRIM(ty_isize, TY_INT,  { g_ty_isize->is_signed = true; g_ty_isize->bits = 64; })
DEF_PRIM(ty_usize, TY_INT,  { g_ty_usize->bits = 64; })
DEF_PRIM(ty_f32,   TY_FLOAT, { g_ty_f32->bits = 32; })
DEF_PRIM(ty_f64,   TY_FLOAT, { g_ty_f64->bits = 64; })
DEF_PRIM(ty_str,   TY_STR,  {})

void types_init(Arena *arena) {
    if (TARENA) return;
    TARENA = arena;
    init_ty_void(arena);
    init_ty_bool(arena);
    init_ty_i8(arena); init_ty_i16(arena); init_ty_i32(arena); init_ty_i64(arena);
    init_ty_u8(arena); init_ty_u16(arena); init_ty_u32(arena); init_ty_u64(arena);
    init_ty_isize(arena); init_ty_usize(arena);
    init_ty_f32(arena); init_ty_f64(arena);
    init_ty_str(arena);
}

Type *ty_ptr(Arena *arena, Type *pointee, bool is_mut) {
    Type *t = (Type *)arena_calloc(arena, sizeof(Type));
    t->kind = TY_PTR;
    t->pointee = pointee;
    t->ptr_mut = is_mut;
    return t;
}

Type *ty_array(Arena *arena, Type *elem, uint64_t len) {
    Type *t = (Type *)arena_calloc(arena, sizeof(Type));
    t->kind = TY_ARRAY;
    t->elem = elem;
    t->arr_len = len;
    return t;
}

Type *ty_struct(Arena *arena, StructDecl *sdecl) {
    /* each struct declaration carries exactly one type instance */
    if (!sdecl->sema_type) {
        Type *t = (Type *)arena_calloc(arena, sizeof(Type));
        t->kind = TY_STRUCT;
        t->sdecl = sdecl;
        sdecl->sema_type = t;
    }
    return sdecl->sema_type;
}

/* Called once per type annotation, i.e. on a very hot parser path. Dispatching
 * on the first character and length first turns the chain of fifteen strcmp
 * calls (one of the larger items in cold-check profiles) into a switch. */
Type *type_from_name(Arena *arena, const char *name) {
    (void)arena;
    if (!name || !name[0]) return NULL;
    switch (name[0]) {
    case 'v':
        return (name[1] == 'o' && name[2] == 'i' && name[3] == 'd' && !name[4]) ? ty_void() : NULL;
    case 'b':
        return (name[1] == 'o' && name[2] == 'o' && name[3] == 'l' && !name[4]) ? ty_bool() : NULL;
    case 's':
        return (name[1] == 't' && name[2] == 'r' && !name[3]) ? ty_str() : NULL;
    case 'i':
        switch (name[1]) {
        case 0: return NULL;
        case '8': return !name[2] ? ty_i8() : NULL;
        case '1':
            return (name[2] == '6' && !name[3]) ? ty_i16() : NULL;
        case '3':
            return (name[2] == '2' && !name[3]) ? ty_i32() : NULL;
        case '6':
            return (name[2] == '4' && !name[3]) ? ty_i64() : NULL;
        case 's':
            return (name[2] == 'i' && name[3] == 'z' && name[4] == 'e' && !name[5]) ? ty_isize() : NULL;
        default: return NULL;
        }
    case 'u':
        switch (name[1]) {
        case 0: return NULL;
        case '8': return !name[2] ? ty_u8() : NULL;
        case '1':
            if (name[2] == '6' && !name[3]) return ty_u16();
            return NULL;
        case '3':
            return (name[2] == '2' && !name[3]) ? ty_u32() : NULL;
        case '6':
            return (name[2] == '4' && !name[3]) ? ty_u64() : NULL;
        case 's':
            return (name[2] == 'i' && name[3] == 'z' && name[4] == 'e' && !name[5]) ? ty_usize() : NULL;
        default: return NULL;
        }
    case 'f':
        if (name[1] == '3') return (name[2] == '2' && !name[3]) ? ty_f32() : NULL;
        if (name[1] == '6') return (name[2] == '4' && !name[3]) ? ty_f64() : NULL;
        return NULL;
    default:
        return NULL;
    }
}

bool type_eq(const Type *a, const Type *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case TY_VOID: case TY_BOOL: case TY_STR:
        return true;
    case TY_INT:
        return a->is_signed == b->is_signed && a->bits == b->bits;
    case TY_FLOAT:
        return a->bits == b->bits;
    case TY_PTR:
        return a->ptr_mut == b->ptr_mut && type_eq(a->pointee, b->pointee);
    case TY_ARRAY:
        return a->arr_len == b->arr_len && type_eq(a->elem, b->elem);
    case TY_STRUCT:
        return a->sdecl == b->sdecl;
    }
    return false;
}

/* name rendering with a rotating scratch buffer */
static char NAMEBUF[8][128];
static int namebuf_i = 0;

static char *namebuf_take(void) {
    namebuf_i = (namebuf_i + 1) & 7;
    return NAMEBUF[namebuf_i];
}

static void type_name_into(const Type *t, StrBuf *sb) {
    if (!t) { sb_puts(sb, "<null>"); return; }
    switch (t->kind) {
    case TY_VOID: sb_puts(sb, "void"); break;
    case TY_BOOL: sb_puts(sb, "bool"); break;
    case TY_STR:  sb_puts(sb, "str"); break;
    case TY_INT: {
        if (t->bits == 64) {
            if (t->is_signed && t == ty_isize()) { sb_puts(sb, "isize"); break; }
            if (!t->is_signed && t == ty_usize()) { sb_puts(sb, "usize"); break; }
        }
        sb_printf(sb, "%s%d", t->is_signed ? "i" : "u", t->bits);
        break;
    }
    case TY_FLOAT:
        sb_printf(sb, "f%d", t->bits);
        break;
    case TY_PTR:
        if (t->ptr_mut) sb_puts(sb, "*mut ");
        else sb_puts(sb, "*");
        type_name_into(t->pointee, sb);
        break;
    case TY_ARRAY:
        sb_puts(sb, "[");
        type_name_into(t->elem, sb);
        sb_printf(sb, "; %llu]", (unsigned long long)t->arr_len);
        break;
    case TY_STRUCT:
        if (t->sdecl) sb_puts(sb, t->sdecl->qualname ? t->sdecl->qualname : t->sdecl->name);
        else sb_puts(sb, t->name_hint ? t->name_hint : "<struct>");
        break;
    }
}

const char *type_name(const Type *t) {
    char *buf = namebuf_take();
    StrBuf sb; sb_init(&sb, TARENA);
    type_name_into(t, &sb);
    snprintf(buf, 128, "%s", sb_cstr(&sb));
    return buf;
}

bool type_is_integer(const Type *t) { return t && t->kind == TY_INT; }
bool type_is_float(const Type *t) { return t && t->kind == TY_FLOAT; }
bool type_is_numeric(const Type *t) { return type_is_integer(t) || type_is_float(t); }
bool type_is_bool(const Type *t) { return t && t->kind == TY_BOOL; }
bool type_is_str(const Type *t) { return t && t->kind == TY_STR; }
bool type_is_void(const Type *t) { return t && t->kind == TY_VOID; }
bool type_is_ptr(const Type *t) { return t && t->kind == TY_PTR; }
bool type_is_array(const Type *t) { return t && t->kind == TY_ARRAY; }
bool type_is_struct(const Type *t) { return t && t->kind == TY_STRUCT; }

bool type_is_assignable(const Type *t) {
    return t && t->kind != TY_VOID;
}

bool int_fits(uint64_t v, bool neg, const Type *t) {
    if (!type_is_integer(t)) return false;
    int bits = t->bits;
    if (t->is_signed) {
        if (neg) return v <= (1ULL << (bits - 1));           /* -2^(b-1) .. -1 */
        uint64_t max = (bits == 64) ? (uint64_t)INT64_MAX : ((1ULL << (bits - 1)) - 1);
        return v <= max;
    }
    if (neg) return false;                                     /* negative into unsigned */
    return bits == 64 || v < (1ULL << bits);
}
