#include <stdio.h>
long long g3;
__attribute__((noinline)) void f(unsigned p0, unsigned g2) { g3 = (int)((g2 <= g3) ? 0 : ((unsigned long long)p0 / ((unsigned long long)g3 | 1))); }
int main(void) { f(65531u, 357u); printf("%s got=%ld want -5\n", g3 == -5 ? "PASS" : "FAIL", (long)g3); return g3 != -5; }
