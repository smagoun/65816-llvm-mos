/* O1+: the compare of a rotated long tests flags left by the wrong instruction (ORAfi & co. lack Defs=[P]). */
#include <stdio.h>
#include <stdlib.h>
#define ROR(a, b) (((a) >> (b)) | ((a) << (32 - (b))))
long l = 0x12345678L;
__attribute__((noreturn, noinline)) void fail(void) { printf("FAIL rotated value compares unequal\n"); exit(1); }
int main(void) { if (ROR(l, 4) != ROR(0x12345678L, 4)) fail(); printf("PASS\n"); return 0; }
