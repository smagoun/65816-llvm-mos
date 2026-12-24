/* A function returning long long put its caller's $C0..$CE words back after freeing the frame that held them. */
#include <stdio.h>
#define N __attribute__((noinline))
struct S { int a, b; }; struct S s[20], t[20]; int calls;
N int ext(int x) { calls++; return x + 1; }
N long long walk(struct S *p, struct S *q, int n) { int r = 0, i = 0; do { r += ext(i) + q->a + q->b; q++; p->a += r; p++; } while (++i < n); return (long long)r * 100000; }
N long outer(struct S *p, struct S *q, int n) { long r = 0; int i = 0; do { r += walk(t, s, 3) / 100000 + q->a; q->b += ext(i); q++; p->b = i; p++; } while (++i < n); return r; }
int main(void) { int i; for (i = 0; i < 20; i++) { s[i].a = i; s[i].b = 2 * i; }
  long r = outer(t + 5, s + 5, 10); int ok = r == 245 && calls == 40 && t[14].b == 9 && s[14].b == 38; printf("%s %ld %d %d %d\n", ok ? "PASS" : "FAIL", r, calls, t[14].b, s[14].b); return !ok; }
