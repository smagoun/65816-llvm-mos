/* A block from alloca could start at an odd address, though it is promised to suit any type, and a plain
   __attribute__((aligned)) meant 16 although no type needs more than 2. */
#include <stdio.h>
#define N __attribute__((noinline))
struct s { char c; int x __attribute__((aligned)); };
N int odd(void *p) { return (int)(unsigned long)p & 1; }
N int fixed(int a) { char *p = __builtin_alloca(9); p[0] = a; return odd(p); }
N int sized(int n) { char *p = __builtin_alloca(n), *q = __builtin_alloca(n + 1); p[0] = q[n] = n; return odd(p) | odd(q); }
N int vla(int n) { int v[n]; char c[n]; v[n - 1] = c[0] = n; return odd(v); }
N int deeper(int n) { return fixed(n) | sized(n) | vla(n); }
int main(void) {
  int bad = fixed(1) | sized(4) | sized(5) | vla(3) | deeper(4) | deeper(5) | (sizeof(struct s) != 4);
  printf("%s\n", bad ? "FAIL" : "PASS"); return bad; }
