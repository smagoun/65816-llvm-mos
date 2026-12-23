/* long long <-> float/double conversions do not link: __floatdidf, __fixdfdi and friends are missing. */
#include <stdio.h>
volatile long long n = 5000000000LL; volatile double d = 6e9;
int main(void) { double x = (double)n; long long y = (long long)d; int ok = x == 5e9 && y == 6000000000LL; printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
