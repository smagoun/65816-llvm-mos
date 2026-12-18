// Far globals (sections .bss.far*, .data.far*, .rodata.far*): variables the
// linker puts in banks of their own, read and written with 24-bit addresses.
// A GS/OS program, linked with --segment-cap so that link816 makes far
// segments; its 120,000 bytes of far bss need two of them, and a .bss that
// size would not link.  Prints "ok" or the checks that failed.
//
//   clang --target=w65816 -O2 -ffunction-sections -Iruntime/include -c ...
//   link816 -o f.bin --text-base 0 --full-bank --segment-cap 0x1000
//     --overflow-cap 0xF000 --manifest f.json --reloc-out f.reloc
//     --multi-seg-expressload runtime/crt0Gsos.o farData.o <runtime objects>
//   omfEmit --manifest f.json --expressload --relocs f.reloc --output f.omf
//
// Before: the address of a far global had the DBR bank (`lda $BE`), and
// link816 kept far sections in the one data bank.
#include <stdio.h>
#include <string.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

#define FAR(kind, name) __attribute__((section("." kind ".far." #name)))
#define FN __attribute__((noinline))

typedef struct { short a; long b; char c, d; short e[4]; } Rec;   // 16 bytes

FAR("bss", big1) short big1[20000];
FAR("bss", big2) short big2[20000];
FAR("bss", big3) char big3[40000];
FAR("bss", rec) Rec rec[100];
FAR("bss", w) short w;
FAR("bss", lv) long lv;
FAR("bss", bv) unsigned char bv;
FAR("data", init) short init[5] = {11, 22, 33, 44, 55};
FAR("rodata", text) const char text[] = "far text";
FAR("data", self) short *self[2] = {&init[1], &big2[7]};   // far -> far
short near1 = 77;
FAR("data", toNear) short *toNear = &near1;                // far -> near
short *table[3] = {&big1[3], &big2[4], &init[2]};          // near -> far
const char *names[2] = {text, text + 4};

static int bad;
static void check(const char *what, long got, long want) {
    if (got != want) {
        printf("%s: %ld, want %ld\n", what, got, want);
        bad++;
    }
}

FN void incw(void) { w++; }
FN void decw(void) { w--; }
FN void addw(short n) { w += n; }
FN short subw(short n) { return n - w; }
FN short bits(short n) { return ((n & w) | 0x100) ^ w; }
FN short lessw(short n) { return n < w; }
FN void zero(void) { w = 0; lv = 0; bv = 0; }
FN short get(const short *p, short i) { return p[i]; }
FN short get1(short i) { return big1[i]; }
FN void put1(short i, short v) { big1[i] = v; }
FN void put2(short i, short v) { big2[i] = v; }
FN char getc3(unsigned short i) { return big3[i]; }
FN void putc3(unsigned short i, char v) { big3[i] = v; }
FN void inc1(short i) { big1[i]++; }
FN short or3(short i) { return big1[i] | big1[i + 3]; }
FN long getl(short i) { return rec[i].b; }
FN void putl(short i, long v) { rec[i].b = v; }
FN Rec *at(short i) { return &rec[i]; }
FN void copyOut(Rec *d, short i) { *d = rec[i]; }
FN void zeroRec(short i) { rec[i].a = 0; rec[i].c = 0; }
FN short sum2(void) { short s = 0; for (short i = 0; i < 20000; i++) s += big2[i]; return s; }
FN void clear1(void) { for (short i = 0; i < 100; i++) big1[i] = 0; }
FN unsigned bankOf(const void *p) { return (unsigned)((unsigned long)p >> 16); }
FN int same(const short *p) { return p == &big2[4]; }

int main(void) {
    Rec r;
    long n = 0;
    for (short i = 0; i < 20000; i++) n |= big1[i] | big2[i];
    for (unsigned short i = 0; i < 40000u; i++) n |= big3[i];
    check("bss starts as 0", n | w | lv | bv, 0);

    w = 5; incw(); incw(); decw(); addw(10);
    check("w", w, 16);
    check("subw", subw(20), 4);
    check("bits", bits(0x18), (0x10 | 0x100) ^ 16);
    check("lessw", lessw(15) * 2 + lessw(16), 2);
    lv = 0x12345678; lv += 0xFFFF; bv = 200; bv += 100;
    check("lv", lv, 0x12355677); check("bv", bv, 44);
    zero();
    check("zero", w | lv | bv, 0);

    for (short i = 0; i < 20000; i++) { put1(i, i); put2(i, i * 3); }
    for (unsigned short i = 0; i < 40000u; i++) putc3(i, (char)i);
    n = 0;
    for (short i = 0; i < 20000; i++) n += (get1(i) != i) + (get(big2, i) != (short)(i * 3));
    for (unsigned short i = 0; i < 40000u; i++) n += getc3(i) != (char)i;
    check("arrays", n, 0);
    check("near untouched", near1, 77);
    inc1(19999); check("inc1", big1[19999], 20000);
    check("or3", or3(1024), 1024 | 1027);
    { short s = 0; for (short i = 0; i < 20000; i++) s += (short)(i * 3); check("sum2", sum2(), s); }
    clear1(); check("clear1", big1[99] + big1[100], 100);

    putl(99, -123456789L); check("getl", getl(99), -123456789L);
    at(98)->c = 7; at(98)->e[3] = 1234; at(98)->a = 9;
    copyOut(&r, 98); check("copy", r.c * 10000L + r.e[3] + r.a, 71243);
    zeroRec(98); check("zeroRec", rec[98].a + rec[98].c + rec[98].e[3], 1234);

    check("init", init[0] + init[4], 66);
    check("text", strcmp(text, "far text") | strcmp(names[1], "text"), 0);
    table[0][0] = 901; table[1][0] = 902; table[2][0] = 903;
    check("near table", big1[3] + big2[4] + init[2], 901 + 902 + 903);
    *self[0] = 23; *self[1] = 24; *toNear = 78;
    check("far table", init[1] * 10000L + big2[7] * 100 + near1, 232478);
    memset(big3, 0x5A, sizeof big3); check("memset", big3[0] + big3[39999], 0xB4);
    memcpy(&big2[100], &big1[200], 50); check("memcpy", big2[124], 224);
    check("same", same(table[1]) * 2 + same(table[0]), 2);
    check("banks differ", bankOf(big1) != bankOf(&near1) && bankOf(big1) != bankOf(big3), 1);
    printf(bad ? "FAIL: %d\n" : "ok: banks %x %x %x %x\n", bad ? bad : bankOf(&near1),
           bankOf(big1), bankOf(big2), bankOf(big3));
    return bad != 0;
}
