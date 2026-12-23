/* float *: wrong mantissa bits, far beyond rounding, for about 1% of operand pairs. */
#include <stdio.h>
#include <string.h>
volatile float a = 1.1f;
int main(void) { float r = a * a; unsigned long b; memcpy(&b, &r, 4); int ok = b == 0x3f9ae148UL; printf("%s 1.1f*1.1f=%08lx (%f) want 3f9ae148 (1.21)\n", ok ? "PASS" : "FAIL", b, (double)r); return !ok; }
