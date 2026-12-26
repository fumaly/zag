#include <stdio.h>
#include <stdlib.h>
int main(void) {
    const long long n = 2500000;
    long long *data = malloc(n * sizeof(long long));
    long long sum = 0;
    for (long long i = 0; i < n; i++) data[i] = i * 3;
    for (long long i = 0; i < n; i++) sum += data[i];
    free(data);
    printf("%lld\n", sum);
    return 0;
}
