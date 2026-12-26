#include <stdio.h>
static long long add(long long a, long long b) { return a + b; }
int main(void) {
    long long x = 0;
    const long long n = 20000000;
    for (long long i = 0; i < n; i++) x = add(x, 1);
    printf("%lld\n", x);
    return 0;
}
