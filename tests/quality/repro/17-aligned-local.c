/* _Alignas on a local is ignored. */
#include <stdio.h>
#include <stdint.h>
__attribute__((noinline)) int off(void *p) { return (int)((uintptr_t)p & 15); }
__attribute__((noinline)) int t(int k) { _Alignas(16) char a[16]; char pad[3]; pad[0] = k; a[0] = k; return off(a) + (pad[0] - k); }
__attribute__((noinline)) int u(int k) { volatile int x = k; return t(k) | t(x); }
int main(void) { int r = u(1); printf("%s misalignment=%d want 0\n", r ? "FAIL" : "PASS", r); return r != 0; }
