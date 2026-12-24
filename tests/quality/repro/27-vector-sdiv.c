/* Dividing a signed vector by powers of two that include 1 returned the dividend. */
#include <stdio.h>
typedef short V __attribute__((vector_size(16)));
#define N __attribute__((noinline))
N void quo(V *r, V *a) { *r = *a / (V){1, 4, 2, 8, 16, 64, 32, 128}; }
N void rem(V *r, V *a) { *r = *a % (V){1, 4, 2, 8, 16, 64, 32, 128}; }
V a = {9903, -9123, 32761, 8191, -7, -323, 12701, -9199};
short q[8] = {9903, -2280, 16380, 1023, 0, -5, 396, -71}, m[8] = {0, -3, 1, 7, -7, -3, 29, -111};
int main(void) { V x, y; int i, bad = 0; quo(&x, &a); rem(&y, &a);
  for (i = 0; i < 8; i++) if (x[i] != q[i] || y[i] != m[i]) { bad++; printf("%d: %d %d, want %d %d\n", i, x[i], y[i], q[i], m[i]); }
  printf("%s\n", bad ? "FAIL" : "PASS"); return bad; }
