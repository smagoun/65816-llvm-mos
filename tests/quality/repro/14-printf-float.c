/* %e and %g are printed as %f, and values >= 2^31 are garbage. */
#include <stdio.h>
#include <string.h>
int main(void) { char a[40], b[40], c[40]; sprintf(a, "%e", 12345.678); sprintf(b, "%g", 1e10); sprintf(c, "%.0f", 5e9);
  int ok = !strcmp(a, "1.234568e+04") && !strcmp(b, "1e+10") && !strcmp(c, "5000000000"); printf("%s %%e=%s want 1.234568e+04, %%g=%s want 1e+10, %%.0f=%s want 5000000000\n", ok ? "PASS" : "FAIL", a, b, c); return !ok; }
