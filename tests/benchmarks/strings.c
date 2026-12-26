#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    /* mirrors Zag: each concatenation allocates a fresh buffer */
    size_t len = 5;
    char *s = malloc(len + 1);
    memcpy(s, "start", len);
    s[len] = 0;
    for (int i = 0; i < 100000; i++) {
        char *n = malloc(len + 2);
        memcpy(n, s, len);
        n[len] = 'x';
        n[len + 1] = 0;
        free(s);
        s = n;
        len += 1;
    }
    printf("%zu\n", len);
    free(s);
    return 0;
}
