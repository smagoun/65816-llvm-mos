/* X -> Y copies are emitted as `txa ; tay`, destroying a live A (O0); at O1+ this runs out of registers. */
#include <stdio.h>
__attribute__((noinline)) int sub(int x, int y) { int r; __asm__ volatile("sty 0xfa\n sec\n sbc 0xfa" : "=a"(r) : "a"(x), "y"(y)); return r; }
int main(void) { int r = sub(1000, 234); printf("%s sub=%d want 766\n", r == 766 ? "PASS" : "FAIL", r); return r != 766; }
