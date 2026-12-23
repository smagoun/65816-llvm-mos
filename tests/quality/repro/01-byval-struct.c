/* A struct passed by value must be a copy; the callee's writes reach the caller's object. */
#include <stdio.h>
struct S { int a, b, c; };
__attribute__((noinline)) void init(struct S *p) { p->a = 1; p->b = 2; p->c = 3; }
__attribute__((noinline)) void bump(struct S *p) { p->a += 98; }
__attribute__((noinline)) int f(struct S s) { bump(&s); return s.a + s.b; }
int main(void) { struct S x; int r; init(&x); r = f(x); bump(&x); printf("%s x.a=%d want 99 (f returned %d)\n", x.a == 99 ? "PASS" : "FAIL", x.a, r); return x.a != 99; }
