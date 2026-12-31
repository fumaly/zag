/* runtime/io/io.c - basic input and unbuffered writes. */
#include "../runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void zag_io_write(const char *p, long long len) {
    zag_rt_prepare_stdout();
    fwrite(p, 1, (size_t)len, stdout);
}

void zag_io_read_all(ZagStr *out) {
    zag_rt_prepare_stdin();
    size_t cap = 4096, len = 0;
    unsigned char *buf = (unsigned char *)malloc(cap + 1);
    if (!buf) goto oom;
    for (;;) {
        if (len + 1 >= cap) {
            size_t ncap = cap * 2;
            unsigned char *nb = (unsigned char *)realloc(buf, ncap + 1);
            if (!nb) { free(buf); goto oom; }
            buf = nb;
            cap = ncap;
        }
        size_t got = fread(buf + len, 1, cap - len, stdin);
        if (got == 0) break;
        len += got;
    }
    buf[len] = '\0';
    out->ptr = buf;
    out->len = (long long)len;
    return;
oom:
    fprintf(stderr, "zag: out of memory reading input\n");
    exit(70);
}

void zag_io_read_line(ZagStr *out) {
    size_t cap = 128, len = 0;
    unsigned char *buf = (unsigned char *)malloc(cap);
    if (!buf) goto oom;
    int c;
    while ((c = fgetc(stdin)) != EOF && c != '\n') {
        if (len + 1 >= cap) {
            cap *= 2;
            unsigned char *nb = (unsigned char *)realloc(buf, cap);
            if (!nb) { free(buf); goto oom; }
            buf = nb;
        }
        buf[len++] = (unsigned char)c;
    }
    buf[len] = '\0';
    out->ptr = buf;
    out->len = (long long)len;
oom:
    fprintf(stderr, "zag: out of memory reading input\n");
    exit(70);
}
