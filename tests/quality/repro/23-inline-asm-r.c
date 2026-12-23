/* Two "r" operands of an inline asm shared A, and %0 was rejected. */
#include <stdio.h>
__attribute__((noinline)) int add(int x, int y) { int r; __asm__ volatile("clc\n lda %1\n adc %2\n sta %0" : "=r"(r) : "r"(x), "r"(y) : "a"); return r; }
int main(void) { int v = add(1000, 234); printf("%s add=%d want 1234\n", v == 1234 ? "PASS" : "FAIL", v); return v != 1234; }
