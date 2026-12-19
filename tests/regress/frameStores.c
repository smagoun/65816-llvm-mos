// Regression: W65816FarPtrStageReuse's dead-store elimination and slot
// tracking.  Stores to the frame that something still reads must stay: after
// longjmp, through a local's address, in a loop's next iteration, by
// va_arg, by a callee, on one side of a branch only.
// The values wanted are a 64-bit host's, with 16-bit int and 32-bit long.
// Prints "ok" or the mismatches, returns 0 if all agree.  A GS/OS program
// (crt0Gsos).
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

#define NOINLINE __attribute__((noinline))

static jmp_buf env;
static int fails;
static volatile int seed = 3;
static int one = 1;

static void check(const char *name, long got, long want) {
    if (got != want) {
        printf("FAIL %s: %ld, not %ld\n", name, got, want);
        fails++;
    }
}

NOINLINE static void jump(int n) { if (n) longjmp(env, n); }

// a, b and c are set before setjmp, changed by nobody, read after longjmp.
NOINLINE static long afterJump(int x, long y) {
    long a = y * x;
    int  b = x ^ 0x55, c = x + 7;
    int  r = setjmp(env);
    if (r < 3)
        jump(r + 1);
    return a + b + c + r;
}

NOINLINE static void put(int *p, int v) { *p = v; }
NOINLINE static int  get(const int *p) { return *p; }

// Locals whose addresses go out, beside spilled values.
NOINLINE static long throughAddress(int x, int *q) {
    int  a = x, b = x * 3, i;
    long s = 0;
    for (i = 0; i < 5; i++) {
        int old = a;
        a = b + i;
        s += get(&a) - old;
        put(&b, a + get(q));
        *q = old;
        s += b;
    }
    return s * 2 + a + b + *q;
}

typedef struct { int a, b; long c; char *p; } Rec;

// Stores through one pointer between uses of another, both spilled.
NOINLINE static long twoPointers(Rec *r, Rec *s, int n) {
    long t = 0;
    int  i, j, k = n, m = n + 1;
    for (i = 0; i < n; i++) {
        r->a = s->b + i;
        s->b = r->a ^ m;
        r->c += s->a;
        s->a = (int)r->c + k;
        for (j = i; j < n; j++) {
            t += r->a * (long)j - s->b;
            r->b = (int)t;
            k = r->b & 31;
        }
        m = k + j;
    }
    return t + r->b + s->a + m + k;
}

NOINLINE static long sum(int n, ...) {
    va_list ap;
    long    t = 0;
    int     i;
    va_start(ap, n);
    for (i = 0; i < n; i++)
        t += (i & 1) ? va_arg(ap, long) : va_arg(ap, int);
    va_end(ap);
    return t;
}

// A value stored on one path, the default on the other, read after both.
NOINLINE static int onePath(int x, int y, int z) {
    int a = x + y, b = y + z, c = z + x, d = x ^ y ^ z;
    if (x & 1) a = get(&one);
    if (y & 1) b = a + d;
    else if (z & 1) c = b - a;
    return a * 2 + b * 3 + c * 5 + d * 7;
}

NOINLINE static long deep(int n, int a, long b) {
    int  l = a + n, m = a ^ n;
    long r;
    if (n == 0)
        return b;
    r = deep(n - 1, l, b + m);
    return r * 3 + l - m;
}

NOINLINE static long long wide(long long a, int n) {
    long long r = 1, q = a;
    for (; n > 0; n--) {
        r = r * 3 + q;
        q = (q >> 1) ^ r;
    }
    return r - q;
}

// A frame over 255 bytes: its far slots, spilled values and arguments among
// them, are read through a frame pointer.
NOINLINE static long farFrame(int a, int b, long c, int *out) {
    signed char big[300];
    int  i, d = a * 3, e = b ^ a, f = a + b, g = a - b, h = b * 5;
    long s = c, u = c ^ a, v = c + b;
    for (i = 0; i < 300; i++)
        big[i] = (signed char)(i * a);
    for (i = 0; i < 40; i++) {
        int k = (big[i * 7] + d) & 127;
        s += big[k] * (long)e + f;
        if (k & 1) {
            d = e + k;
            put(out, g);
        } else {
            f ^= h;
            g = get(out) + d;
        }
        e = f - g + (int)u;
        u = v + s;
        v ^= (long)h << 3;
        h += big[(k + i) & 255];
        big[k] = (signed char)e;
    }
    return s + u * 3 + v + d + e + f + g + h + a + b + c + *out;
}

// Calls of different depths whose cleanups the compiler may share.
NOINLINE static int twoDepths(int x, int y, int z) {
    int r = x + y, t = y - z;
    if (x & 1)
        r = (int)sum(3, x, (long)y, z);
    else if (x & 2)
        r = (int)sum(5, x, (long)y, z, (long)r, t);
    t += r;
    r = t ^ z;
    put(&one, r);
    return r * 3 + t + x;
}

int main(void) {
    int  x = seed, q = 11;
    Rec  r = { 1, 2, 3, 0 }, s = { 4, 5, 6, 0 };
    check("afterJump", afterJump(x, 100000L), 300099L);
    check("throughAddress", throughAddress(x, &q), 764L);
    check("twoPointers", twoPointers(&r, &s, 7), 3847L);
    check("sum", sum(4, 1, 200000L, x, -5L), 199999L);
    check("onePath1", onePath(x, 2, 5), 81L);
    check("onePath2", onePath(4, x, 9), 240L);
    check("onePath3", onePath(6, 2, x), 65L);
    check("deep", deep(6, x, 5L), 69202L);
    check("wide", (long)(wide(123456789LL, 9) >> 20), 203073L);
    q = 4;
    check("farFrame", farFrame(x, 1234, 567890L, &q), 53395837L);
    check("twoDepths1", twoDepths(x, 20, 300), 835L);
    check("twoDepths2", twoDepths(2, x, 71), -395L);
    check("twoDepths3", twoDepths(4, 5, x), 39L);
    printf(fails ? "%d wrong\n" : "ok\n", fails);
    return fails != 0;
}
