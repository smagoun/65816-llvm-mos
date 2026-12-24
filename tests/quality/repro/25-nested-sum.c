/* A nested loop that sums its outer counter ran once at -O1 and -Os: the counter became 16 bits, its test became undef. */
#include <stdio.h>
__attribute__((noinline)) unsigned long f(int n) { int i, j; unsigned long s = 0; for (i = 0; i < n; i++) for (j = 0; j < 6; j++) s += (unsigned)i + 883; return s; }
int main(void) { unsigned long r = f(7); printf("%s %lu\n", r == 37212UL ? "PASS" : "FAIL", r); return r != 37212UL; }
