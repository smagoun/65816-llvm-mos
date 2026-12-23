/* Signed 64-bit / and %: __udivmoddi_core overwrites the sign saved in $FA. */
#include <stdio.h>
volatile long long n = 100, d = 7, m = -100;
int main(void) { long q = n / d, r = n % d, q2 = m / d; int ok = q == 14 && r == 2 && q2 == -14;
  printf("%s 100/7=%ld want 14, 100%%7=%ld want 2, -100/7=%ld want -14\n", ok ? "PASS" : "FAIL", q, r, q2); return !ok; }
