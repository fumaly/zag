#include <stdio.h>
int main(void) {
    double x = 1.0;
    const long long n = 20000000;
    for (long long i = 0; i < n; i++) {
        x = x * 1.0000001 + 0.5;
    }
    printf("%.6g\n", x);
    return 0;
}
