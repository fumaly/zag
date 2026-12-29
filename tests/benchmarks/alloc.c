#include <stdio.h>
#include <stdlib.h>
int main(void) {
    long long sink = 0;
    for (int i = 0; i < 1000000; i++) {
        void *p = malloc(64);
        sink += (long long)(size_t)p & 1;
        free(p);
    }
    printf("%lld\n", sink);
    return 0;
}
