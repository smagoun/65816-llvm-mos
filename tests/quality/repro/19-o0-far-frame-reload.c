/* O0: a reload the allocator put between a call and the code that restores $F6 used the callee's frame pointer. */
#include <stdio.h>
__attribute__((noinline)) void leaf(int *q) { char big[400]; int i; for (i = 0; i < 400; i++) big[i] = 0x55; for (i = 0; i < 60; i++) q[i] = big[i]; }
#define S1(i) q[i] = 1001 + 7 * (i);
#define S5(i) S1(i) S1(i + 1) S1(i + 2) S1(i + 3) S1(i + 4)
#define S20(i) S5(i) S5(i + 5) S5(i + 10) S5(i + 15)
#define ALL S20(0) S20(20) S20(40)
__attribute__((noinline)) void f(int *q) { ALL leaf(q); ALL }
int main(void) { static int q[60]; int i, bad = 0; f(q); for (i = 0; i < 60; i++) if (q[i] != 1001 + 7 * i) bad++; printf("%s wrong=%d want 0\n", bad ? "FAIL" : "PASS", bad); return bad != 0; }
