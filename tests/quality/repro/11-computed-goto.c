/* GNU labels-as-values: a static table of labels jumps to the wrong place. */
#include <stdio.h>
__attribute__((noinline)) int run(const unsigned char *p) { static void *const t[] = {&&inc, &&dbl, &&end}; int a = 1; goto *t[*p++]; inc: a++; goto *t[*p++]; dbl: a *= 2; goto *t[*p++]; end: return a; }
int main(void) { static const unsigned char c[] = {0, 1, 0, 2}; int r = run(c); printf("%s run=%d want 5\n", r == 5 ? "PASS" : "FAIL", r); return r != 5; }
