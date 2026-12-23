/* float + - / and int/double -> float truncate instead of rounding to nearest. */
#include <stdio.h>
#include <string.h>
volatile float a = 1.0f, b = 3.0f; volatile unsigned long u = 0x80000081UL; volatile double d = 0.1;
static unsigned long bits(float f) { unsigned long b; memcpy(&b, &f, 4); return b; }
int main(void) { float q = 2 * a / b, f = (float)u, g = (float)d; int ok = bits(q) == 0x3f2aaaabUL && bits(f) == 0x4f000001UL && bits(g) == 0x3dcccccdUL;
  printf("%s 2/3=%08lx want 3f2aaaab, (float)0x80000081=%08lx want 4f000001, (float)0.1=%08lx want 3dcccccd\n", ok ? "PASS" : "FAIL", bits(q), bits(f), bits(g)); return !ok; }
