/* An "m" operand of an inline asm crashed the compiler. */
#include <stdio.h>
#include <stdlib.h>
#define N __attribute__((noinline))
int g = 1000; long gl = 0x12345678L; struct S { int a, b, c; } gs = { 1, 2, 3 };
N int load(int *p) { int r; __asm__ volatile("lda %1" : "=a"(r) : "m"(*p)); return r; }
N void store(int *p, int v) { __asm__ volatile("sta %0" : "=m"(*p) : "a"(v)); }
N int global(void) { __asm__ volatile("lda %0\n clc\n adc %1\n sta %0" : "+m"(g) : "m"(gs.c) : "a"); return g; }
N int local(int x, int y) { int l = x, m = y; __asm__ volatile("lda %0\n sec\n sbc %1\n sta %0" : "+m"(l), "+m"(m) : : "a"); return l * 10 + m; }
N int element(int i) { int a[8]; for (int k = 0; k < 8; k++) a[k] = k * k; __asm__ volatile("lda %0\n inc a\n sta %0" : "+m"(a[i]) : : "a"); int s = 0; for (int k = 0; k < 8; k++) s += a[k]; return s * 10 + (a[i] == i * i + 1); }
N int high(void) { int r; __asm__ volatile("ldy #2\n lda %1,y" : "=a"(r) : "m"(gl) : "y"); return r; }
N char byte(char *p) { char r; __asm__ volatile("lda %1\n and #0xff" : "=a"(r) : "m"(*p)); return r; }
N int mixed(int a, int *p, int b) { int r; __asm__ volatile("clc\n adc %2\n adc %3" : "=a"(r) : "a"(a), "m"(*p), "r"(b)); return r; }
N struct S whole(struct S s) { __asm__ volatile("ldy #4\n lda %0,y\n inc a\n sta %0,y" : "+m"(s) : : "a", "y"); return s; }
N int any(int x) { int r = x; __asm__ volatile("" : "+g"(r)); __asm__ volatile("" : : "g"(r), "g"(x) : "memory"); return r + x; }
N int four(int *a, int *b, int *c, int *d) { __asm__ volatile("lda %1\n clc\n adc %2\n adc %3\n sta %0" : "=m"(*a) : "m"(*b), "m"(*c), "m"(*d) : "a"); return *a; }
/* The value the asm left must be read again, not remembered. */
N int reread(void) { int l = 5; int *q = &l; *q = 6; __asm__ volatile("lda %0\n asl a\n sta %0" : "+m"(l) : : "a"); return l + *q; }
static int bad, n;
static void ck(const char *what, long got, long want) { n++; if (got != want) { bad++; printf("FAIL %s=%ld want %ld\n", what, got, want); } }
int main(void) {
    int v = 7, w = 0, a = 0, b = 100, c = 20, d = 3; int *h = malloc(4);
    ck("load", load(&v), 7); store(&w, 99); ck("store", w, 99);
    store(h + 1, 1234); ck("heap", load(h + 1), 1234);
    ck("global", global(), 1003); ck("local", local(30, 4), 264);
    ck("element", element(3), 1411); ck("high", high(), 0x1234);
    ck("byte", byte(&"Az"[1]), 'z'); ck("mixed", mixed(1, &v, 40), 48);
    struct S s = whole(gs); ck("whole", s.a * 100 + s.b * 10 + s.c, 124); ck("original", gs.c, 3);
    ck("any", any(21), 42); ck("four", four(&a, &b, &c, &d), 123); ck("reread", reread(), 24);
    if (!bad) printf("PASS %d checks\n", n);
    return bad;
}
