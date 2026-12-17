// Signed i16 division and remainder by a power of two, inline
// (W65816TargetLowering::BuildSDIVPow2 / BuildSREMPow2), checked for every
// 16-bit x and every divisor +-1 .. +-16384 and -32768 against __divhi3 /
// __modhi3 (the divisor read through a volatile, so not a constant); and
// abs() for every x.  Prints "ok" or the first mismatches, returns 0 if all
// agree.  A GS/OS program (crt0Gsos): its reference divides are about 4
// million __divhi3 / __modhi3 calls, which Golden Gate runs in 5 seconds.
//
// Before: each division and remainder by a constant here was a __divhi3 /
// __modhi3 call, about 530 cycles (BuildSDIVPow2 returned the node
// unchanged).  After: inline shifts.
#include <stdio.h>
#include <stdlib.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

static int bad;
static void check(const char *what, short x, short d, short got, short want) {
    if (got != want) {
        if (bad < 8)
            printf("%s %d, %d: %d, want %d\n", what, x, d, got, want);
        bad++;
    }
}

#define DIVISOR(D)                                                         \
    __attribute__((noinline)) static void test_##D(short x, short d) {    \
        volatile short vd = d;                                            \
        check("/", x, d, (short)(x / (D)), (short)(x / vd));              \
        check("%", x, d, (short)(x % (D)), (short)(x % vd));              \
    }
#define NEG(D)                                                             \
    __attribute__((noinline)) static void test_n##D(short x, short d) {   \
        volatile short vd = d;                                            \
        check("/", x, d, (short)(x / -(D)), (short)(x / vd));             \
        check("%", x, d, (short)(x % -(D)), (short)(x % vd));             \
    }
DIVISOR(1) DIVISOR(2) DIVISOR(4) DIVISOR(8) DIVISOR(16) DIVISOR(32) DIVISOR(64)
DIVISOR(128) DIVISOR(256) DIVISOR(512) DIVISOR(1024) DIVISOR(2048)
DIVISOR(4096) DIVISOR(8192) DIVISOR(16384)
NEG(1) NEG(2) NEG(4) NEG(8) NEG(16) NEG(32) NEG(64) NEG(128) NEG(256)
NEG(512) NEG(1024) NEG(2048) NEG(4096) NEG(8192) NEG(16384)

__attribute__((noinline)) static void test_min(short x) {
    volatile short vd = (short)0x8000;
    check("/", x, vd, (short)(x / (short)0x8000), (short)(x / vd));
    check("%", x, vd, (short)(x % (short)0x8000), (short)(x % vd));
}

__attribute__((noinline)) static short absOf(short x) { return (short)abs(x); }

int main(void) {
    long n = 0;
    unsigned short u = 0;
    do {
        short x = (short)u;
        test_1(x, 1); test_2(x, 2); test_4(x, 4); test_8(x, 8); test_16(x, 16);
        test_32(x, 32); test_64(x, 64); test_128(x, 128); test_256(x, 256);
        test_512(x, 512); test_1024(x, 1024); test_2048(x, 2048);
        test_4096(x, 4096); test_8192(x, 8192); test_16384(x, 16384);
        test_n1(x, -1); test_n2(x, -2); test_n4(x, -4); test_n8(x, -8);
        test_n16(x, -16); test_n32(x, -32); test_n64(x, -64);
        test_n128(x, -128); test_n256(x, -256); test_n512(x, -512);
        test_n1024(x, -1024); test_n2048(x, -2048); test_n4096(x, -4096);
        test_n8192(x, -8192); test_n16384(x, -16384);
        test_min(x);
        check("abs", x, 0, absOf(x), (short)(x < 0 ? -x : x));
        n++;
    } while (++u != 0);
    printf(bad ? "FAIL: %d wrong of %ld x\n" : "ok: %ld x\n", bad ? bad : n, n);
    return bad ? 1 : 0;
}
