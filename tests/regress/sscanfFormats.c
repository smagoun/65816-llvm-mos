// sscanf's formats.  A GS/OS program, built and linked as farData.c (there).
// Prints "ok" or the lines of the checks that failed.
//
// Before: no field width, no %[, no *, no h: "%31s %199[^\n]" matched nothing.
#include <stdio.h>
#include <string.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

static int bad;
#define CHECK(e) do { if (!(e)) { printf("line %d\n", __LINE__); bad++; } } while (0)

int main(void) {
    char a[32], b[200];
    int x = 0, y = 0, z = 0;
    unsigned int u = 0;
    long l = 0;
    short h[2] = {0, 0x1234};
    signed char c[2] = {0, 0x12};

    // what worked before
    CHECK(sscanf("12 -7 0xFF 999", "%d %d %x %d", &x, &y, &u, &z) == 4 && x == 12 && y == -7 && u == 255 && z == 999);
    CHECK(sscanf("-100000 17", "%ld %o", &l, &u) == 2 && l == -100000L && u == 15);
    CHECK(sscanf("0x1F 017 9", "%i %i %i", &x, &y, &z) == 3 && x == 31 && y == 15 && z == 9);
    CHECK(sscanf("ab 5%", "%s %d%%", a, &x) == 2 && strcmp(a, "ab") == 0 && x == 5);
    // widths
    CHECK(sscanf("key b  # x\n", "%31s %199[^\n]", a, b) == 2 && strcmp(a, "key") == 0 && strcmp(b, "b  # x") == 0);
    CHECK(sscanf("loop\n", "%31s %199[^\n]", a, b) == 1 && strcmp(a, "loop") == 0);
    CHECK(sscanf("abcdef", "%3s%s", a, b) == 2 && strcmp(a, "abc") == 0 && strcmp(b, "def") == 0);
    CHECK(sscanf("20261218", "%4d%2d%2d", &x, &y, &z) == 3 && x == 2026 && y == 12 && z == 18);
    CHECK(sscanf("xyz", "%2c", a) == 1 && a[0] == 'x' && a[1] == 'y');
    // sets
    CHECK(sscanf("dead]1", "%[]a-f]%d", a, &x) == 2 && strcmp(a, "dead]") == 0 && x == 1);
    CHECK(sscanf("a=b", "%[^=]=%s", a, b) == 2 && strcmp(a, "a") == 0 && strcmp(b, "b") == 0);
    CHECK(sscanf("5", "%[a-z]", a) == 0);
    // not stored, sizes, the count
    CHECK(sscanf("1 2 3", "%*d %d %*d%n", &x, &y) == 1 && x == 2 && y == 5);
    CHECK(sscanf("-5 -6", "%hd %hhd", &h[0], &c[0]) == 2 && h[0] == -5 && h[1] == 0x1234 && c[0] == -6 && c[1] == 0x12);
    // the input ended, or did not match
    CHECK(sscanf("", "%d", &x) == EOF && sscanf("  \n", "%s", a) == EOF);
    CHECK(sscanf("a", "%d", &x) == 0 && sscanf("7 a", "%d %d", &x, &y) == 1 && sscanf("7", "%d %d", &x, &y) == 1);
    CHECK(sscanf("1 2", "%lld", &l) == 0);

    if (!bad) printf("ok\n");
    return bad;
}
