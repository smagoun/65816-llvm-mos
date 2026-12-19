// Signed i16 and i32 compares by the sign of the difference
// (emitSignedDiff in W65816ISelLowering.cpp), checked against unsigned
// compares of the numbers with their sign bits turned: each predicate as a
// branch, a 0/1 value and a select, of two arguments, of memory through
// pointers, of globals and of constants, and of numbers whose difference
// the compiler knows not to overflow.  Every 16-bit x against the numbers
// in V, and every pair of V's as the high and low halves of i32s.
// Prints "ok" or the first mismatches, returns 0 if all agree.  A GS/OS
// program (crt0Gsos).
#include <stdio.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

static int bad;
static void check(const char *what, long a, long b, unsigned got, unsigned want) {
    if (got != want) {
        if (bad < 8)
            printf("%s %ld, %ld: %x, want %x\n", what, a, b, got, want);
        bad++;
    }
}

#define F __attribute__((noinline)) static
static volatile unsigned sink;
short ga, gb;
long gl, gm;

// Four predicates, each a bit; BR by branches on a volatile, SEL by selects.
#define BOOL(a, b) ((unsigned)((a) < (b)) | (unsigned)((a) <= (b)) << 1 | \
                    (unsigned)((a) > (b)) << 2 | (unsigned)((a) >= (b)) << 3)
#define BR(a, b) sink = 0; if ((a) < (b)) sink |= 1; if ((a) <= (b)) sink |= 2; \
                 if ((a) > (b)) sink |= 4; if ((a) >= (b)) sink |= 8; return sink
F unsigned boolArgs(short a, short b) { return BOOL(a, b); }
F unsigned brArgs(short a, short b) { BR(a, b); }
F unsigned brPtrs(const short *a, const short *b) { BR(*a, *b); }
F unsigned brGlobals(void) { BR(ga, gb); }
F unsigned brGlobalR(short a) { BR(a, gb); }
F unsigned brComputed(short a, short b) { BR((short)(a + 3), (short)(b ^ 5)); }
F short minArgs(short a, short b) { return a < b ? a : b; }
F short maxArgs(short a, short b) { return a > b ? a : b; }
F unsigned brBytes(signed char a, signed char b) { BR(a, b); }
F unsigned brHalves(short a, short b) { BR(a >> 1, b >> 1); }
F unsigned brPositive(short a, short b) { BR(a & 0x7fff, b & 0x7fff); }
F unsigned brShifted(short a) { BR(a >> 1, 100); }
F unsigned brShiftedN(short a) { BR(a >> 1, -100); }
F unsigned brK(short a) { BR(a, 100); }
F unsigned brKN(short a) { BR(a, -100); }
F unsigned brKMax(short a) { BR(a >> 1, 32766); }
F unsigned brKMin(short a) { BR(a >> 1, -16384); }
F unsigned boolLong(long a, long b) { return BOOL(a, b); }
F unsigned brLong(long a, long b) { BR(a, b); }
F unsigned brLongG(long a) { BR(a, gm); }
F unsigned brLongK(long a) { BR(a, 0x12345L); }
// A count against a limit that changes, with a value kept across it.
F short upTo(short from, short to) {
    short n = 0;
    for (short i = from; i < to && n < 20; i++) n++;
    return n;
}

F unsigned want16(short a, short b) {
    volatile unsigned short x = (unsigned short)a ^ 0x8000u, y = (unsigned short)b ^ 0x8000u;
    return BOOL(x, y);
}
F unsigned want32(long a, long b) {
    volatile unsigned long x = (unsigned long)a ^ 0x80000000ul, y = (unsigned long)b ^ 0x80000000ul;
    return BOOL(x, y);
}

static const short V[] = { 0, 1, -1, 2, -2, 99, 100, 101, -99, -100, -101, 255, 256, -256, 16383, 16384,
                           -16384, -16385, 32766, 32767, -32767, -32768 };
#define N ((int)(sizeof V / sizeof V[0]))

int main(void) {
    for (int i = 0; i < N; i++) {
        short b = V[i];
        unsigned short u = 0;
        gb = b;
        do {
            short a = (short)u;
            unsigned w = want16(a, b);
            check("bool", a, b, boolArgs(a, b), w);
            check("branch", a, b, brArgs(a, b), w);
            check("global", a, b, brGlobalR(a), w);
            if ((u & 15) == 0 || (short)(a - b) < 3 || a > 32760) {
                ga = a;
                check("pointers", a, b, brPtrs(&a, &b), w);
                check("globals", a, b, brGlobals(), w);
                check("computed", a, b, brComputed(a, b), want16((short)(a + 3), (short)(b ^ 5)));
                check("min", a, b, (unsigned)minArgs(a, b), (unsigned)(w & 1 ? a : b));
                check("max", a, b, (unsigned)maxArgs(a, b), (unsigned)(w & 4 ? a : b));
                check("bytes", a, b, brBytes((signed char)a, (signed char)b),
                      want16((signed char)a, (signed char)b));
                check("halves", a, b, brHalves(a, b), want16(a >> 1, b >> 1));
                check("positive", a, b, brPositive(a, b), want16(a & 0x7fff, b & 0x7fff));
            }
            u += i < 4 || i >= N - 4 ? 1 : 7;
        } while (u >= (i < 4 || i >= N - 4 ? 1 : 7));
        short d = upTo(b, (short)(b / 2));
        check("loop", b, b / 2, (unsigned)d, b >= b / 2 ? 0u : (unsigned)(b / 2 - b < 20 ? b / 2 - b : 20));
    }
    unsigned short u = 0;
    do {
        short a = (short)u;
        check("100", a, 100, brK(a), want16(a, 100));
        check("-100", a, -100, brKN(a), want16(a, -100));
        check("half 100", a, 100, brShifted(a), want16(a >> 1, 100));
        check("half -100", a, -100, brShiftedN(a), want16(a >> 1, -100));
        check("half 32766", a, 32766, brKMax(a), want16(a >> 1, 32766));
        check("half -16384", a, -16384, brKMin(a), want16(a >> 1, -16384));
    } while (++u);
    for (int i = 0; i < N * N; i++) {
        long a = ((long)V[i / N] << 16) | (unsigned short)V[i % N];
        check("long k", a, 0x12345L, brLongK(a), want32(a, 0x12345L));
        for (int j = i % 3; j < N * N; j += 3) {
            long b = ((long)V[j / N] << 16) | (unsigned short)V[j % N];
            unsigned w = want32(a, b);
            gm = b;
            check("long bool", a, b, boolLong(a, b), w);
            check("long branch", a, b, brLong(a, b), w);
            check("long global", a, b, brLongG(a), w);
        }
    }
    printf(bad ? "%d wrong\n" : "ok\n", bad);
    return bad != 0;
}
