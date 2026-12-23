/* ptrdiff_t in stddef.h must be the type the compiler gives p - q. */
#include <stdio.h>
#include <stddef.h>
int main(void) { char *p = 0; int a = sizeof(ptrdiff_t), b = sizeof(p - p); printf("%s sizeof ptrdiff_t=%d, sizeof(p-q)=%d\n", a == b ? "PASS" : "FAIL", a, b); return a != b; }
