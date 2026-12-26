/* runtime/math/math.c - math passthroughs to libm. */
#include "../runtime.h"

#include <math.h>

double zag_math_abs(double x) { return fabs(x); }
long long zag_math_abs_i(long long x) { return x < 0 ? -x : x; }
double zag_math_sqrt(double x) { return sqrt(x); }
double zag_math_pow(double b, double e) { return pow(b, e); }
double zag_math_floor(double x) { return floor(x); }
double zag_math_ceil(double x) { return ceil(x); }
double zag_math_round(double x) { return round(x); }
double zag_math_min(double a, double b) { return a < b ? a : b; }
double zag_math_max(double a, double b) { return a > b ? a : b; }
long long zag_math_min_i(long long a, long long b) { return a < b ? a : b; }
long long zag_math_max_i(long long a, long long b) { return a > b ? a : b; }
