#include <stdio.h>
static unsigned char g1 = 1;
__attribute__((noinline)) long f(unsigned long p) { if ((~g1) != 128) { if ((p << 2) == 0xFFFFFFFFUL) { } } return 0; }
int main(void) { long r = f(255UL); printf("%s got=%ld want 0\n", r ? "FAIL" : "PASS", r); return r != 0; }
