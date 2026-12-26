/* runtime/io/io.c - basic input and unbuffered writes. */
#include "../runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void zag_io_write(const char *p, long long len) {
    zag_rt_prepare_stdout();
    fwrite(p, 1, (size_t)len, stdout);
}

ZagStr zag_io_read_line(void) {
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
    ZagStr r;
    r.ptr = buf;
    r.len = (long long)len;
    return r;
oom:
    fprintf(stderr, "zag: out of memory reading input\n");
    exit(70);
}
