/* runtime/core/core.c - printing and panic helpers. */
#include "../runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void zag_print_str(const char *p, long long len) {
    zag_rt_prepare_stdout();
    fwrite(p, 1, (size_t)len, stdout);
    fputc('\n', stdout);
}

void zag_print_i64(long long v) {
    zag_rt_prepare_stdout();
    fprintf(stdout, "%lld\n", v);
}

void zag_print_u64(unsigned long long v) {
    zag_rt_prepare_stdout();
    fprintf(stdout, "%llu\n", v);
}

void zag_print_f64(double v) {
    zag_rt_prepare_stdout();
    fprintf(stdout, "%.6g\n", v);
}

void zag_print_bool(unsigned char v) {
    zag_rt_prepare_stdout();
    fputs(v ? "true\n" : "false\n", stdout);
}

void zag_bounds_fail(const char *file, long long line, long long len, long long idx) {
    fflush(stdout);
    fprintf(stderr, "zag: array index out of bounds: index %lld, length %lld (at %s:%lld)\n",
            idx, len, file, line);
    exit(1);
}

void zag_slice_fail(const char *file, long long line, long long lo, long long hi) {
    fflush(stdout);
    fprintf(stderr, "zag: invalid slice bounds: [%lld..%lld] (at %s:%lld)\n",
            lo, hi, file, line);
    exit(1);
}

void zag_core_panic(ZagStr message) {
    const char *p = (const char *)message.ptr;
    long long len = message.len;
    fflush(stdout);
    fprintf(stderr, "zag: panic: %.*s\n", (int)len, p);
    exit(1);
}
