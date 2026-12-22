// Regression: a global array indexed by a signed value that is negative at
// run time.  Selection used `lda sym,x` with the index in X, and the 65816
// adds X unsigned, across the bank: index -1 read sym + 0xFFFF, in the next
// bank, not the byte before the array (matchGlobalIndex).
//
// C leaves such an access undefined, but programs do it on purpose, and it
// means the byte before the array to every other compiler for the machine.
// Each array here has a neighbour before it in a section of their own, so
// what a negative index must find is known: loads and stores of 1, 2 and 4
// bytes, a constant added to or taken from the index, in the data bank and
// in a far section (long,x).  Prints "ok" or the mismatches, returns 0 if
// all agree.  A GS/OS program (crt0Gsos), linked as farData.c is.
#include <stdio.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

#define FN __attribute__((noinline))
#define IN(name) __attribute__((section(name)))

typedef struct { short a; char b, c; long d; } Rec;   // 8 bytes

static int bad;
FN static void check(const char *what, short i, long got, long want) {
    if (got != want) {
        if (bad < 12)
            printf("%s %d: %ld, want %ld\n", what, i, got, want);
        bad++;
    }
}

// BEFORE elements in front, SIZE in the array, SIZE after it.
#define BEFORE 8
#define SIZE   60

#define ACCESSES(P, SECTION)                                                  \
    IN(SECTION "b") unsigned char P##b0[BEFORE] = {1};                        \
    IN(SECTION "b") unsigned char P##b[SIZE / 10][10] = {{1}};                \
    IN(SECTION "w") short P##w0[BEFORE] = {1};                                \
    IN(SECTION "w") short P##w[SIZE] = {1};                                   \
    IN(SECTION "l") long P##l0[BEFORE] = {1};                                 \
    IN(SECTION "l") long P##l[SIZE] = {1};                                    \
    IN(SECTION "r") Rec P##r0[BEFORE] = {{1}};                                \
    IN(SECTION "r") Rec P##r[SIZE] = {{1}};                                   \
    FN int   P##getb(short i) { return (&P##b[0][0])[i]; }                    \
    FN int   P##gets(short i) { return ((signed char *)P##b)[i]; }            \
    FN short P##getw(short i) { return P##w[i]; }                             \
    FN long  P##getl(short i) { return P##l[i]; }                             \
    FN int   P##getc(short i) { return P##r[i].c; }                           \
    FN long  P##getd(short i) { return P##r[i].d; }                           \
    FN int   P##getv(short i) { return ((volatile unsigned char *)P##b)[i]; } \
    FN int   P##down(short i) { return (&P##b[0][0])[i - 3]; }                \
    FN short P##downw(short i) { return P##w[i - 3]; }                        \
    FN short P##up(short i) { return P##w[i + 2]; }                           \
    FN int   P##row(short y, short x) { return P##b[y][x]; }                  \
    FN int   P##byte(signed char i) { return (&P##b[0][0])[i]; }              \
    FN int   P##wide(long i) { return (&P##b[0][0])[i]; }                     \
    FN int   P##uns(unsigned short i) { return (&P##b[0][0])[i]; }            \
    FN void  P##putb(short i, char v) { (&P##b[0][0])[i] = v; }               \
    FN void  P##putw(short i, short v) { P##w[i] = v; }                       \
    FN void  P##putl(short i, long v) { P##l[i] = v; }                        \
    FN void  P##putd(short i, long v) { P##r[i - 1].d = v; }                  \
    FN void  P##incw(short i) { P##w[i]++; }                                  \
    FN void  P##orb(short i) { (&P##b[0][0])[i] |= 0x80; }                    \
    /* a loop down past the start */                                          \
    FN long  P##sum(short from, short to) {                                   \
        long s = 0;                                                           \
        for (short i = from; i >= to; i--) s += P##w[i];                      \
        return s;                                                             \
    }                                                                         \
    FN static void P##fill(void) {                                            \
        for (int i = 0; i < BEFORE; i++) {                                    \
            int v = i - BEFORE;                                               \
            P##b0[i] = 100 + v; P##w0[i] = 1000 + v; P##l0[i] = 100000 + v;   \
            P##r0[i].c = 50 + v; P##r0[i].d = 200000 + v;                     \
        }                                                                     \
        for (int i = 0; i < SIZE; i++) {                                      \
            (&P##b[0][0])[i] = 100 + i; P##w[i] = 1000 + i;                   \
            P##l[i] = 100000 + i; P##r[i].c = 50 + i; P##r[i].d = 200000 + i; \
        }                                                                     \
    }                                                                         \
    FN static void P##test(void) {                                            \
        check(#P "layout", 0, (P##b0 + BEFORE == &P##b[0][0]) +               \
              (P##w0 + BEFORE == P##w) + (P##l0 + BEFORE == P##l) +           \
              (P##r0 + BEFORE == P##r), 4);                                   \
        P##fill();                                                            \
        for (short i = 3 - BEFORE; i < SIZE - 2; i++) {                       \
            check(#P "getb", i, P##getb(i), 100 + i);                         \
            check(#P "gets", i, P##gets(i), (signed char)(100 + i));          \
            check(#P "getw", i, P##getw(i), 1000 + i);                        \
            check(#P "getl", i, P##getl(i), 100000 + i);                      \
            check(#P "getc", i, P##getc(i), 50 + i);                          \
            check(#P "getd", i, P##getd(i), 200000 + i);                      \
            check(#P "getv", i, P##getv(i), 100 + i);                         \
            check(#P "down", i, P##down(i), 97 + i);                          \
            check(#P "downw", i, P##downw(i), 997 + i);                       \
            check(#P "up", i, P##up(i), 1002 + i);                            \
            check(#P "row", i, P##row(2, i - 20), 100 + i);                   \
            check(#P "byte", i, P##byte(i), 100 + i);                         \
            check(#P "wide", i, P##wide(i), 100 + i);                         \
            if (i >= 0) check(#P "uns", i, P##uns(i), 100 + i);               \
        }                                                                     \
        check(#P "sum", 0, P##sum(9, -BEFORE), 18 * 1000L + 45 - 36);         \
        P##putb(-1, 7); P##putb(-2, 8); P##orb(-3); P##putb(0, 9);            \
        check(#P "putb", -1, P##b0[BEFORE - 1], 7);                           \
        check(#P "putb", -2, P##b0[BEFORE - 2], 8);                           \
        check(#P "orb", -3, P##b0[BEFORE - 3], 97 | 0x80);                    \
        check(#P "putb", 0, P##b[0][0], 9);                                   \
        P##putw(-1, 0x1234); P##incw(-2);                                     \
        check(#P "putw", -1, P##w0[BEFORE - 1], 0x1234);                      \
        check(#P "incw", -2, P##w0[BEFORE - 2], 999);                         \
        P##putl(-1, 0x12345678L); P##putd(0, 0x87654321L);                    \
        check(#P "putl", -1, P##l0[BEFORE - 1], 0x12345678L);                 \
        check(#P "putd", 0, P##r0[BEFORE - 1].d, 0x87654321L);                \
        check(#P "rest", 0, P##b0[BEFORE - 4] + P##w0[BEFORE - 3] + P##l[0],  \
              96 + 997 + 100000L);                                            \
    }

// Valid C, wrong for a related reason: loop strength reduction addresses
// lsrB as lsrB - 200000 + (200000 + i), an offset matchGlobalIndex refused,
// and the pointer built instead took the data bank with no borrow.
static unsigned char lsrB[60];
static long lsrL[60];
FN static void lsrFill(void) {
    for (int i = 0; i < 60; i++) { lsrB[i] = 100 + i; lsrL[i] = 200000 + i; }
}

ACCESSES(near_, ".data.neg")
ACCESSES(far_, ".data.far.neg")

int main(void) {
    lsrFill();
    for (volatile int i = 0; i < 60; i++) {
        check("lsrB", i, lsrB[i], 100 + i);
        check("lsrL", i, lsrL[i], 200000L + i);
    }
    near_test();
    far_test();
    printf(bad ? "FAIL: %d\n" : "ok\n", bad);
    return bad != 0;
}
