#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    /* Mirrors Zag's owned append: grow the existing buffer with realloc. */
    size_t len = 5;
    char *s = malloc(len + 1);
    memcpy(s, "start", len);
    s[len] = 0;
    for (int i = 0; i < 100000; i++) {
        s = realloc(s, len + 2);
        s[len] = 'x';
        len += 1;
        s[len] = 0;
    }
    printf("%zu\n", len);
    free(s);
    return 0;
}
