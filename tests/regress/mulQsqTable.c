// Regression test for the quarter-square table (__umulhisi3_qsq) being
// read through the wrong bank.
//
// __umulhisi3, __mulhi3 and the other multiplies take a fast path when both
// operands are below 256: a*b = T[a+b] - T[|a-b|], with the table read
// `lda __umulhisi3_qsq,y` -- an absolute address, so through DBR, the data
// bank.  The table was in .text, though.  That works while the program is
// one bank, but once code and data are in different banks (link816
// --segment-cap / --multi-seg-expressload, any program over 64 KB) the
// reads land in the data bank at the table's code-bank offset, and every
// product of two numbers below 256 comes out wrong.
//
// Fix: the table goes in .rodata, which link816 keeps in the data bank.
//
// The checks multiply small operands through noinline helpers so the
// products are not folded.  It prints "ok", or the first wrong products
// and "FAIL", and returns 0 when all are right.  It MUST be linked with code
// and data in different banks to show the bug, so it is a GS/OS program
// (crt0Gsos) rather than a MAME image, e.g.
//   link816 crt0Gsos.o mulQsqTable.o libc.o ... libgcc.o --text-base 0
//       --full-bank --segment-cap 0x1000 --multi-seg-expressload
//       --manifest m.json --reloc-out m.reloc
//   omfEmit --manifest m.json --expressload --relocs m.reloc --output t.omf
// Before the fix, under Golden Gate: 17*13 gave 0, and 285 of the 320
// products were wrong.

#include <stdio.h>
#include <iigs/toolbox.h>

// 56,000 bytes of data: segment 1 (data and the first code) then fills most of a
// bank, so GS/OS loads the runtime's code segment into another one.  Small
// segments can share a bank, which hides the bug.
volatile unsigned char pad[56000u] = {1};

void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

__attribute__((noinline)) static unsigned short mul16(unsigned short a, unsigned short b) {
    return (unsigned short)(a * b);
}

__attribute__((noinline)) static unsigned long mul16x32(unsigned short a, unsigned short b) {
    return (unsigned long)a * b;
}

__attribute__((noinline)) static short smul16(short a, short b) {
    return (short)(a * b);
}

int main(void) {
    unsigned short a, b;
    int bad = 0;
    for (a = 0; a < 256; a += 17) {
        for (b = 0; b < 256; b += 13) {
            // the expected product by repeated addition: volatile, or
            // clang makes it a multiply too, wrong in the same way
            volatile unsigned short want = 0;
            unsigned short i;
            for (i = 0; i < b; i++)
                want += a;
            if (mul16(a, b) != want || mul16x32(a, b) != want ||
                smul16((short)a, (short)b) != (short)want) {
                if (bad < 4)
                    printf("%u*%u: %u %lu %d, want %u\n", a, b, mul16(a, b),
                           mul16x32(a, b), smul16((short)a, (short)b), want);
                bad++;
            }
        }
    }
    pad[0]++;
    printf(bad ? "FAIL: %d wrong\n" : "ok\n", bad);
    return bad ? 1 : 0;
}
