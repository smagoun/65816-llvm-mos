// Regression: loops that end on another counter than the source's
// (W65816CounterFold), and a zero stored and passed on in A.
//
// Each sum is known in advance.  The loops cover constant and variable turn
// counts, steps up and down, a pointer that crosses a bank, no turns at all,
// and more turns than the pointer's low word can tell apart.  passZero is
// `g = 0; f(0);`, which became `stz g ; jsl f` with A not set.  Prints "ok"
// or the mismatches, returns 0 if all agree.  A GS/OS program (crt0Gsos),
// linked as farData.c is.
#include <stdio.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

#define FN __attribute__((noinline))
typedef unsigned short U;

static U tab[600];
U stored;                             // not static: that made it one byte
static int bad;

FN static void check(const char *what, long got, long want) {
    if (got != want) {
        printf("%s: %ld, want %ld\n", what, got, want);
        bad++;
    }
}

FN static U sum40(const U *p) {
    U s = 0;
    for (U i = 0; i < 40; i++) s += p[i];
    return s;
}
FN static U sumDown(const U *p) {
    U s = 0;
    for (short i = 39; i >= 0; i--) s = s * 3 + p[i];
    return s;
}
FN static U sumTo(const U *p, U n) {
    U s = 0;
    if (n > 600) return 0;
    for (U i = 0; i < n; i++) s += p[i];
    return s;
}
FN static U sumBy(const U *p, short from, short to) {
    U s = 0;
    for (short i = from; i < to; i += 7) s += p[i];
    return s;
}
FN static U untilHit(const U *p, U n, U v) {
    U s = 0;
    if (n > 600) return 0;
    for (U i = 0; i < n; i++) { if (p[i] == v) break; s++; }
    return s;
}
// Reads the same word n times over through a pointer stepped by 2, masked:
// up to 65535 turns.
FN static U manyTurns(const char *p, U n) {
    U s = 0;
    for (U i = 0; i < n; i++) { s++; if (((long)(p + 2L * i) & 1) != ((long)p & 1)) s = 7; }
    return s;
}

static volatile short none;
FN static short echo(short x) { return x + none; }
FN static short passZero(void) {
    echo(3);                          // leaves 3 in A
    stored = 0;
    return echo(0);
}

int main(void) {
    static unsigned char near64K[2];
    U i, down = 0;
    for (i = 0; i < 600; i++) tab[i] = i + 1;
    for (i = 40; i > 0; i--) down = down * 3 + i;
    check("sum40", sum40(tab), 820);
    check("sum40 at 100", sum40(tab + 100), 4820);
    check("sumDown", sumDown(tab), down);
    check("sumTo 0", sumTo(tab, 0), 0);
    check("sumTo 1", sumTo(tab, 1), 1);
    check("sumTo 600", sumTo(tab, 600), 49228);       // 180300 - 2 * 65536
    check("sumBy 0", sumBy(tab, 5, 5), 0);
    check("sumBy 1", sumBy(tab, 5, 6), 6);
    check("sumBy 5..40", sumBy(tab, 5, 40), 100);
    check("sumBy 5..41", sumBy(tab, 5, 41), 141);
    check("untilHit", untilHit(tab, 600, 123), 122);
    check("untilHit none", untilHit(tab, 600, 0), 600);
    check("manyTurns", manyTurns((char *)near64K, 65535u), 65535L);
    check("manyTurns half", manyTurns((char *)near64K, 40000u), 40000L);
    {
        // The words around a bank's end: a handle's block of over 64K has one.
        void **h = (void **)NewHandle(0x10100L, MMStartUp(), 0xC000, 0L);
        U *p;
        if (h && *h) {
            p = (U *)((((long)*h + 0xFFFFL) & 0xFF0000L) - 40);
            if ((long)p < (long)*h) p = (U *)((long)p + 0x10000L);
            if ((long)p + 80 <= (long)*h + 0x10100L) {
                for (i = 0; i < 40; i++) p[i] = i + 1;
                check("across banks", sum40(p), 820);
                check("across banks, variable", sumTo(p, 33), 561);
            }
            DisposeHandle((void *)h);
        }
    }
    stored = 9;
    check("echo", echo(3), 3);
    check("passZero", passZero(), 0);
    check("stored", stored, 0);
    if (!bad) printf("ok\n");
    return bad;
}
