/* The linker packed sections without regard to the alignment of the globals in them. */
#include <stdio.h>
char a = 1; __attribute__((aligned(16))) int d16 = 5;
const char b = 2; const __attribute__((aligned(256))) int r256 = 6;
char c; __attribute__((aligned(128))) int z128;
char *volatile p[] = {(char *)&d16, (char *)&r256, (char *)&z128, &a, (char *)&b, &c};
int main(void) {
  int ok = !((long)p[0] & 15) && !((long)p[1] & 255) && !((long)p[2] & 127) && d16 == 5 && r256 == 6 && !z128;
  printf("%s %lx %lx %lx\n", ok ? "PASS" : "FAIL", (long)p[0], (long)p[1], (long)p[2]); return !ok; }
