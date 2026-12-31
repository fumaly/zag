/* runtime/strings/strings.c - UTF-8 byte-slice string helpers. */
#include "../runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned char *zag_str_concat(const char *a, long long alen,
                              const char *b, long long blen) {
    if (alen < 0) alen = 0;
    if (blen < 0) blen = 0;
    size_t n = (size_t)(alen + blen);
    unsigned char *p = (unsigned char *)malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "zag: out of memory in string concatenation (%zu bytes)\n", n);
        exit(70);
    }
    if (alen) memcpy(p, a, (size_t)alen);
    if (blen) memcpy(p + alen, b, (size_t)blen);
    return p;
}

/* Append that may take ownership of `a`.  When a_owned is true the old
 * buffer is reallocated in place, which turns repeated `s = s + t` loops
 * into amortized O(n) instead of leaking every intermediate string. */
unsigned char *zag_str_concat_owned(const char *a, long long alen,
                                    const char *b, long long blen,
                                    unsigned char a_owned) {
    if (!a_owned || !a)
        return zag_str_concat(a, alen, b, blen);
    if (alen < 0) alen = 0;
    if (blen < 0) blen = 0;
    size_t n = (size_t)(alen + blen);
    unsigned char *p = (unsigned char *)realloc((void *)a, n ? n : 1);
    if (!p) {
        p = (unsigned char *)malloc(n ? n : 1);
        if (!p) {
            fprintf(stderr, "zag: out of memory in string concatenation (%zu bytes)\n", n);
            exit(70);
        }
        if (alen) memcpy(p, a, (size_t)alen);
        free((void *)a);
    }
    if (blen) memcpy(p + alen, b, (size_t)blen);
    return p;
}

unsigned char zag_str_eq(const char *a, long long alen,
                         const char *b, long long blen) {
    if (alen != blen) return 0;
    if (alen == 0) return 1;
    return memcmp(a, b, (size_t)alen) == 0;
}

unsigned char zag_str_contains(const char *h, long long hl,
                               const char *n, long long nl) {
    if (nl == 0) return 1;
    if (hl < nl || hl <= 0) return 0;
    for (long long i = 0; i + nl <= hl; i++)
        if (h[i] == n[0] && memcmp(h + i, n, (size_t)nl) == 0) return 1;
    return 0;
}

/* std library API (std/strings) */
long long zag_strings_len(const char *s, long long len) {
    (void)s;
    return len;
}

void zag_strings_concat(ZagStr *out,
                        const char *a, long long alen,
                        const char *b, long long blen) {
    out->ptr = zag_str_concat(a, alen, b, blen);
    out->len = (alen > 0 ? alen : 0) + (blen > 0 ? blen : 0);
}

unsigned char zag_strings_eq(const char *a, long long alen,
                             const char *b, long long blen) {
    return zag_str_eq(a, alen, b, blen);
}

unsigned char zag_strings_contains(const char *h, long long hl,
                                   const char *n, long long nl) {
    return zag_str_contains(h, hl, n, nl);
}

unsigned char zag_strings_byte_at(const char *s, long long len, long long i) {
    if (i < 0 || i >= len) return 0;
    return (unsigned char)s[i];
}
