/* Loops that walk to an end mark step Y instead of the pointer: the walk may be longer than 64 KB, and start anywhere. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N __attribute__((noinline))
N __attribute__((no_builtin)) long len(const char *s) { const char *p = s; while (*p) p++; return p - s; }
N __attribute__((no_builtin)) unsigned short len16(const char *s) { const char *p = s; while (*p) p++; return p - s; }
N __attribute__((no_builtin)) char *copy(char *d, const char *s) { while ((*d++ = *s++)) {} return d; }
N int *zero(int *p) { while (*p) p++; return p; }
N long words(const int *s) { const int *p = s; while (*p) p++; return p - s; }
static int bad;
static void ck(const char *what, long got, long want) { if (got != want) { bad++; printf("FAIL %s=%ld want %ld\n", what, got, want); } }
int main(void) {
    static const long at[] = { 0, 1, 300, 65279, 65534, 65535, 65536, 69999 };
    unsigned i = 0, step = 1; char *a = malloc(70002L), *b = malloc(70002L);
    /* Bare metal (tests/quality/mame) has a small heap, all of these banks to itself, and little time. */
    if (!a || !b) { a = (char *)0x04FF00L; b = (char *)0x06FF80L; i = 2; step = 8; }
    memset(a, 'x', 70001L);
    for (; i < sizeof at / sizeof *at; i += step) {
        long n = at[i];
        a[n] = 0;
        ck("len", len(a), n); ck("len16", len16(a), (unsigned short)n); ck("inside", len(a + n / 2), n - n / 2);
        memset(b, 'y', 70001L);
        ck("copy", copy(b, a) - b, n + 1); ck("same", memcmp(a, b, n + 1), 0); ck("after", n < 69999 ? b[n + 1] : 'y', 'y');
        a[n] = 'x';
        long w = n / 2;
        ((int *)a)[w] = 0;
        ck("zero", zero((int *)a) - (int *)a, w); ck("words", words((int *)a), w);
        ((int *)a)[w] = 0x7878;
    }
    if (!bad) printf("PASS\n");
    return bad;
}
