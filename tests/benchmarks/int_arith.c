#include <stdio.h>
int main(void) {
    long long x = 0;
    const long long n = 50000000;
    for (long long i = 0; i < n; i++) {
        x = x + i * 2 - (i % 7);
    }
    printf("%lld\n", x);
    return 0;
}
