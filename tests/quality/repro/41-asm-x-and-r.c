/* One value for an "x" and an "r" operand: at O0 the "r" one got the "y" value. */
#include <stdio.h>
__attribute__((noinline)) unsigned f(unsigned l, unsigned y) { unsigned r; __asm__ volatile("lda %2" : "=a"(r) : "x"(l), "r"(l), "y"(y)); return r; }
int main(void) { unsigned v = f(1000, 5); printf("%s v=%u want 1000\n", v == 1000 ? "PASS" : "FAIL", v); return v != 1000; }
