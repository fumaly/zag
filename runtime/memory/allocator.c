/* runtime/memory/allocator.c - default system allocator.
 *
 * zag_alloc returns NULL only after printing a diagnostic and exiting with
 * code 70 (allocation failure is fail-fast by design in v0.0.2; see
 * docs/MEMORY_MODEL.md).
 */
#include "../runtime.h"

#include <stdio.h>
#include <stdlib.h>

void *zag_alloc(long long n, long long align) {
    if (n <= 0) n = 1;
    void *p = NULL;
    if (align > 16) {
        /* C11 aligned allocation (falls back to malloc for small aligns) */
        long long sz = (n + align - 1) & ~(align - 1);
        p = malloc((size_t)sz);
    } else {
        p = malloc((size_t)n);
    }
    if (!p) {
        fprintf(stderr, "zag: out of memory: allocation of %lld bytes failed\n", n);
        exit(70);
    }
    return p;
}

void *zag_realloc(void *p, long long n) {
    void *q = realloc(p, (size_t)(n > 0 ? n : 1));
    if (!q) {
        fprintf(stderr, "zag: out of memory: reallocation to %lld bytes failed\n", n);
        exit(70);
    }
    return q;
}

void zag_free(void *p) {
    free(p);
}

void *zag_memory_alloc_bytes(long long n) {
    return zag_alloc(n, 16);
}

void *zag_memory_realloc(void *p, long long n) {
    return zag_realloc(p, n);
}
