/* runtime.h - shared declarations for the Zag C runtime.
 *
 * The runtime is deliberately small: allocation, printing, string helpers,
 * math passthroughs, and trap helpers. It has no global state and no
 * dependency beyond libc/libm.
 */
#ifndef ZAG_RUNTIME_H
#define ZAG_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <stdio.h>

/* Zag output is byte-oriented; stop the CRT from translating \n to \r\n. */
static inline void zag_rt_prepare_stdout(void) {
    static int done = 0;
    if (!done) {
        _setmode(_fileno(stdout), _O_BINARY);
        done = 1;
    }
}

/* Source and token streams are byte-oriented too, so CRLF must survive. */
static inline void zag_rt_prepare_stdin(void) {
    static int done = 0;
    if (!done) {
        _setmode(_fileno(stdin), _O_BINARY);
        done = 1;
    }
}
#else
static inline void zag_rt_prepare_stdout(void) {}
static inline void zag_rt_prepare_stdin(void) {}
#endif

#if defined(_WIN32) && defined(ZAGRT_BUILD)
#define ZAGRT_API __declspec(dllexport)
#else
#define ZAGRT_API
#endif

/* a Zag str value as seen from C: { ptr, len } */
typedef struct ZagStr {
    unsigned char *ptr;
    long long len;
} ZagStr;

#ifdef __cplusplus
extern "C" {
#endif

/* core: printing */
ZAGRT_API void zag_print_str(const char *p, long long len);
ZAGRT_API void zag_print_i64(long long v);
ZAGRT_API void zag_print_u64(unsigned long long v);
ZAGRT_API void zag_print_f64(double v);
ZAGRT_API void zag_print_bool(unsigned char v);

/* core: aborts with a message on stderr and exit code 1 */
ZAGRT_API void zag_core_panic(const char *p, long long len);

/* memory */
ZAGRT_API void *zag_alloc(long long n, long long align);
ZAGRT_API void *zag_realloc(void *p, long long n);
ZAGRT_API void zag_free(void *p);
ZAGRT_API void *zag_memory_alloc_bytes(long long n);
ZAGRT_API void *zag_memory_realloc(void *p, long long n);

/* strings (internal helpers) */
ZAGRT_API unsigned char *zag_str_concat(const char *a, long long alen,
                                        const char *b, long long blen);
ZAGRT_API unsigned char zag_str_eq(const char *a, long long alen,
                                   const char *b, long long blen);
ZAGRT_API unsigned char zag_str_contains(const char *h, long long hl,
                                         const char *n, long long nl);

/* strings (standard-library API: std/strings).
 * Zag str is passed to C as its two scalar parts; a returned str is written
 * through an out pointer so the extern ABI is pointer/scalar on every host. */
ZAGRT_API long long zag_strings_len(const char *s, long long len);
ZAGRT_API void zag_strings_concat(ZagStr *out,
                                  const char *a, long long alen,
                                  const char *b, long long blen);
ZAGRT_API unsigned char zag_strings_eq(const char *a, long long alen,
                                       const char *b, long long blen);
ZAGRT_API unsigned char zag_strings_contains(const char *h, long long hl,
                                             const char *n, long long nl);
ZAGRT_API unsigned char zag_strings_byte_at(const char *s, long long len, long long i);

/* io */
ZAGRT_API void zag_io_write(const char *p, long long len);
ZAGRT_API void zag_io_read_line(ZagStr *out);
ZAGRT_API void zag_io_read_all(ZagStr *out);

/* math */
ZAGRT_API double zag_math_abs(double x);
ZAGRT_API long long zag_math_abs_i(long long x);
ZAGRT_API double zag_math_sqrt(double x);
ZAGRT_API double zag_math_pow(double b, double e);
ZAGRT_API double zag_math_floor(double x);
ZAGRT_API double zag_math_ceil(double x);
ZAGRT_API double zag_math_round(double x);
ZAGRT_API double zag_math_min(double a, double b);
ZAGRT_API double zag_math_max(double a, double b);
ZAGRT_API long long zag_math_min_i(long long a, long long b);
ZAGRT_API long long zag_math_max_i(long long a, long long b);

/* traps (called by generated bounds checks) */
ZAGRT_API void zag_bounds_fail(const char *file, long long line,
                               long long len, long long idx);
ZAGRT_API void zag_slice_fail(const char *file, long long line,
                              long long lo, long long hi);

#ifdef __cplusplus
}
#endif

#endif /* ZAG_RUNTIME_H */
