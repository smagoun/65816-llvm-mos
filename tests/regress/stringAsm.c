// libgcc.s's strlen, strcpy, strcat, strcmp, strchr, memcmp and memchr
// against plain C, over lengths, alignments, bytes of 0x80 up, blocks that
// cross a bank and blocks of 64 KB and more.  A GS/OS program, built and
// linked as farData.c (there).  Prints "ok" or the lines that failed.
#include <stdio.h>
#include <string.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

typedef unsigned char u8;
static int bad;
#define CHECK(x) do { if (!(x)) { if (bad++ < 20) printf("line %d: %d %d\n", __LINE__, n, at); } } while (0)

static size_t cLen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static int cCmp(const u8 *a, const u8 *b, size_t n, int str) {
    for (; n--; a++, b++) {
        if (*a != *b) return *a - *b;
        if (str && !*a) return 0;
    }
    return 0;
}
static char *cChr(char *s, int c, size_t n, int str) {
    for (; n--; s++) {
        if (*s == (char)c) return s;
        if (str && !*s) return 0;
    }
    return 0;
}

// around a bank's end: the handle is 192 KB, so it holds two whole banks' ends
// (n, at, p, q and was are static, as the compiler runs out of registers
// with them all in one function)
static int n, at;
static char *p, *q, was;
static void change(int i) {
    was = q[i];
    CHECK(strchr(p, p[i]) == cChr(p, p[i], n, 1));
    CHECK(memchr(p, p[i], n) == cChr(p, p[i], n, 0));
    CHECK(memchr(p, p[i], i) == cChr(p, p[i], i, 0));
    q[i] = (char)(was ^ 0x81);
    CHECK(strcmp(p, q) == cCmp((u8 *)p, (u8 *)q, n, 1));
    CHECK(memcmp(p, q, n) == cCmp((u8 *)p, (u8 *)q, n, 0));
    CHECK(memcmp(q, p, n) == cCmp((u8 *)q, (u8 *)p, n, 0));
    CHECK(memcmp(p, q, i) == 0);
    q[i] = 0;
    CHECK(strcmp(p, q) == (u8)p[i] && strcmp(q, p) == -(int)(u8)p[i] && strlen(q) == (size_t)i);
    q[i] = was;
}
static void around(char *a, char *b) {
    static const int lens[] = { 0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 33, 64 };
    for (int l = 0; l < 12; l++) for (at = -3; at <= 0; at++) {
        n = lens[l];
        p = a + at * (n / 3 + 1); q = b + at;
        for (int i = -2; i < n + 4; i++) { p[i] = (char)(i * 37 + 129); q[i] = p[i]; }
        for (int i = 0; i < n; i++) if (!p[i]) p[i] = q[i] = 1;
        p[n] = 0; q[n] = 0; q[n + 1] = 99;
        CHECK(strlen(p) == (size_t)n);
        CHECK(strcmp(p, q) == 0);
        CHECK(memcmp(p, q, n) == 0 && memcmp(p, q, n + 1) == 0);
        CHECK(strchr(p, 0) == p + n && strchr(p, 256) == p + n);
        CHECK(memchr(p, 0, n) == 0 && memchr(p, 0, n + 1) == p + n);
        for (int i = 0; i < n; i++) change(i);
        CHECK(strchr(p, 200) == cChr(p, 200, n + 1, 1));
        memset(q - 1, 7, n * 2 + 6);
        CHECK(strcpy(q, p) == q && memcmp(q, p, n + 1) == 0 && q[-1] == 7 && q[n + 1] == 7);
        CHECK(strcat(q, p) == q && cLen(q) == (size_t)n * 2 && q[n * 2 + 1] == 7);
        CHECK(cCmp((u8 *)q, (u8 *)p, n, 0) == 0 && cCmp((u8 *)q + n, (u8 *)p, n + 1, 0) == 0);
    }
}

int main(void) {
    unsigned short id = MMStartUp();
    void **h = NewHandle(0x50000UL, id, 0xC000, 0);     // locked, fixed
    char *big, *one, *two;
    long i;
    if (!h) { printf("no memory\n"); return 1; }
    big = *h;
    one = (char *)(((unsigned long)big + 0xFFFF) & 0xFF0000UL);  // the first bank's start in it
    if (one - big < 400) one += 0x10000;
    two = one + 0x10000;
    around(one + 0x4000, two + 0x4000);
    around(one, two + 0x4000);
    around(one + 0x4000, two);
    around(one, two);
    n = at = 0;

    // more than 64 KB, from an odd place in a bank
    two = one + 0x18123L; one += 5;
    memset(one, 'x', 0x2BFF0L);
    one[0x2BFF0L] = 0;
    CHECK(strlen(one) == 0x2BFF0L);
    CHECK(strchr(one, 'y') == 0 && strchr(one, 0) == one + 0x2BFF0L);
    CHECK(memcmp(one, two, 0x10000L) == 0 && memcmp(one, two, 0x12345L) == 0);
    for (n = 0; n < 2; n++) {
        p = two + (n ? 0x12344L : 0xFFFFL);
        *p = 'z';
        CHECK(memcmp(one, two, 0x12345L) == 'x' - 'z');
        CHECK(memchr(two, 'z', 0x12345L) == p && memchr(two, 'z', p - two) == 0);
        CHECK(strchr(two, 'z') == p && strcmp(one, two) == 'x' - 'z');
        *p = 'x';
    }
    one[0x11111L] = 0;
    i = (long)strlen(one);
    CHECK(i == 0x11111L && strcpy(one + 0x12000L, one) == one + 0x12000L);
    CHECK(strlen(one + 0x12000L) == 0x11111L && strcmp(one, one + 0x12000L) == 0);
    one[4] = 0; strcpy(one + 0x10800L, "abc");
    CHECK(strcat(one, one + 0x10800L) == one && strcmp(one, "xxxxabc") == 0);
    if (!bad) printf("ok\n"); else printf("%d failed\n", bad);
    return bad != 0;
}
