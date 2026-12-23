/* A variable-length array or alloca moves SP; fixed locals are then addressed from the moved SP. */
#include <stdio.h>
volatile int v = 4;
__attribute__((noinline)) int al(int n) { int k = n + 1; char *p = __builtin_alloca(n); p[0] = 1; p[n - 1] = 2; char *q = __builtin_alloca(n); q[0] = 5; q[n - 1] = 6; return p[0] + p[n - 1] + q[0] + q[n - 1] + k * 100; }
__attribute__((noinline)) int d2(int n) { int a[n][n]; int i, j, s = 0; for (i = 0; i < n; i++) for (j = 0; j < n; j++) a[i][j] = i * n + j; for (i = 0; i < n; i++) for (j = 0; j < n; j++) s += a[i][j]; return s; }
__attribute__((noinline)) int pr(int n) { int a[n]; int i, s = 0; char b[30]; for (i = 0; i < n; i++) a[i] = i; for (i = 0; i < n; i++) { sprintf(b, "%x", a[i]); s = s * 10 + b[0] - '0'; } return s; }
int main(void) { int a = al(v), b = d2(v), c = pr(v), ok = a == 514 && b == 120 && c == 123; printf("%s alloca=%d want 514, 2-D=%d want 120, loop=%d want 123\n", ok ? "PASS" : "FAIL", a, b, c); return !ok; }
