// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// strtol / strtoul — kept in their own translation unit because adding
// them to libc.c bumped the libc.s layout enough that vprintf's branch
// distances exceeded our BranchExpand threshold (caught by printf("%d
// ok") segfaulting).  Their own .o keeps them out of the way.

// No #include: the smoke test builds this file without the runtime's
// include path, where these headers would be the host's.
extern int errno;
#define ERANGE     34
#define LONG_MAX   2147483647L
#define LONG_MIN   (-LONG_MAX - 1)
#define ULONG_MAX  0xFFFFFFFFUL
#define LLONG_MAX  9223372036854775807LL
#define LLONG_MIN  (-LLONG_MAX - 1)
#define ULLONG_MAX 0xFFFFFFFFFFFFFFFFULL

extern int isspace(int);

static int charDigit(char c, int base) {
    int d = -1;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'z') d = 10 + c - 'a';
    else if (c >= 'A' && c <= 'Z') d = 10 + c - 'A';
    if (d < 0 || d >= base) return -1;
    return d;
}


// Skip white space, a sign and the "0x" of base 16; resolve base 0.
// Returns the first digit's address.  The "0" of an octal number is left
// as a digit, so that "0" alone counts as a number.
static const char *scanPrefix(const char *s, int *base, int *neg) {
    while (isspace(*s)) s++;
    *neg = (*s == '-');
    if (*s == '-' || *s == '+') s++;
    if ((*base == 0 || *base == 16) && s[0] == '0' &&
        (s[1] == 'x' || s[1] == 'X') && charDigit(s[2], 16) >= 0) {
        *base = 16;
        return s + 2;
    }
    if (*base == 0) *base = (*s == '0') ? 8 : 10;
    return s;
}


// The digits of a number.  On overflow the result is ULONG_MAX, *over is
// set, and the rest of the digits are still consumed.
static unsigned long scanUL(const char *nptr, char **endptr, int base,
                            int *neg, int *over) {
    const char *first = scanPrefix(nptr, &base, neg);
    const char *s = first;
    unsigned long n = 0;
    int d;
    *over = 0;
    while ((d = charDigit(*s, base)) >= 0) {
        s++;
        // base <= 36, so n * base + d fits as long as n < 2^26.
        if (n >> 26) {
            unsigned long lo = (n & 0xFFFFul) * (unsigned)base + (unsigned)d;
            unsigned long hi = (n >> 16) * (unsigned)base + (lo >> 16);
            if (hi >> 16) *over = 1;
            n = (hi << 16) | (lo & 0xFFFFul);
        } else {
            n = n * (unsigned)base + (unsigned)d;
        }
    }
    if (endptr) *endptr = (char *)(s != first ? s : nptr);
    return *over ? ULONG_MAX : n;
}

unsigned long strtoul(const char *nptr, char **endptr, int base) {
    int neg, over;
    unsigned long n = scanUL(nptr, endptr, base, &neg, &over);
    if (over) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    return neg ? 0ul - n : n;
}

long strtol(const char *nptr, char **endptr, int base) {
    int neg, over;
    unsigned long n = scanUL(nptr, endptr, base, &neg, &over);
    if (n > (unsigned long)LONG_MAX + (unsigned)neg) {
        errno = ERANGE;
        return neg ? LONG_MIN : LONG_MAX;
    }
    // Negate as unsigned: the magnitude of LONG_MIN does not fit in long.
    return neg ? (long)(0ul - n) : (long)n;
}


// ---- Long-long (64-bit) variants ------------------------------------

static unsigned long long scanULL(const char *nptr, char **endptr, int base,
                                  int *neg, int *over) {
    const char *first = scanPrefix(nptr, &base, neg);
    const char *s = first;
    unsigned long long n = 0;
    int d;
    *over = 0;
    while ((d = charDigit(*s, base)) >= 0) {
        s++;
        // As in scanUL, in two 32-bit halves.
        unsigned long long lo =
            (unsigned long long)(unsigned long)n * (unsigned)base + (unsigned)d;
        unsigned long long hi =
            (unsigned long long)(unsigned long)(n >> 32) * (unsigned)base +
            (unsigned long)(lo >> 32);
        if (hi >> 32) *over = 1;
        n = (hi << 32) | (unsigned long)lo;
    }
    if (endptr) *endptr = (char *)(s != first ? s : nptr);
    return *over ? ULLONG_MAX : n;
}

unsigned long long strtoull(const char *nptr, char **endptr, int base) {
    int neg, over;
    unsigned long long n = scanULL(nptr, endptr, base, &neg, &over);
    if (over) {
        errno = ERANGE;
        return ULLONG_MAX;
    }
    return neg ? 0ull - n : n;
}

long long strtoll(const char *nptr, char **endptr, int base) {
    int neg, over;
    unsigned long long n = scanULL(nptr, endptr, base, &neg, &over);
    if (n > (unsigned long long)LLONG_MAX + (unsigned)neg) {
        errno = ERANGE;
        return neg ? LLONG_MIN : LLONG_MAX;
    }
    return neg ? (long long)(0ull - n) : (long long)n;
}


long long atoll(const char *s) {
    return strtoll(s, 0, 10);
}


// ---- Float parsing (atof / strtod / strtof) -------------------------
//
// The result is the exact value of the text rounded once, to nearest, ties
// to even, subnormals included.  The digits go into one big integer.  It is
// multiplied by a power of ten, or shifted up by whole words and divided by
// one: floor(floor(x / a) / b) is floor(x / (a * b)), so dividing by 10000
// again and again is exact, and a remainder anywhere only has to be
// remembered.  The top 64 bits and whether anything is below them decide the
// rounding.  Short inputs take a few words; only extreme ones are slow.

typedef unsigned long long u64;

// A number halfway between two doubles has at most 768 significant digits;
// of the digits after that many it only matters whether one is not 0.
#define FP_DIGITS 772
#define FP_WORDS  240       // 10^(772 + 324), and 6 more words

// w[0..n-1] = w * mul + add, least significant word first; the new n.
static __attribute__((noinline)) int bigMulAdd(unsigned int *w, int n,
                                               unsigned int mul,
                                               unsigned int add) {
    for (int i = 0; i < n; i++) {
        unsigned long t = (unsigned long)w[i] * mul + add;
        w[i] = (unsigned int)t;
        add  = (unsigned int)(t >> 16);
    }
    if (add) w[n++] = add;
    return n;
}


// w /= 10000; the remainder.  See divBy10000 in snprintf.c.
static __attribute__((noinline)) unsigned int bigDiv10000(unsigned int *w,
                                                          int n) {
    unsigned int rem = 0;
    while (n-- > 0) {
        unsigned int lo = w[n];
        unsigned int q =
            (unsigned int)(((unsigned long)rem * 53687u) >> 13) + (lo >> 14);
        rem = lo - q * 10000u;
        while (rem >= 10000u) {
            rem -= 10000u;
            q++;
        }
        w[n] = q;
    }
    return rem;
}


// The bits of m * 2^(e - 63), m's leading 1 at bit 63 and `more` saying that
// the value goes on below m, as a double or (single) a float.
static __attribute__((noinline)) u64 fpRound(u64 m, long e, int more,
                                             int single) {
    int  mbits = single ? 23 : 52;
    int  emax  = single ? 127 : 1023;
    int  drop  = 63 - mbits;
    int  biased;
    u64  q;
    u64  half;
    u64  rest;
    if (e > emax) {
        errno = ERANGE;
        return (u64)(2 * emax + 1) << mbits;
    }
    if (e < -emax - 100) e = -emax - 100;       // far below the smallest one
    biased = (int)e + emax;
    if (biased <= 0) {
        drop += 1 - biased;
        biased = 1;
    }
    q = 0;
    if (drop <= 64) {
        if (drop < 64) q = m >> drop;
        half = 1ULL << (drop - 1);
        rest = m & (half + half - 1);
        if (rest > half || (rest == half && (more || ((unsigned int)q & 1)))) q++;
        if (rest) more = 1;
    } else {
        more = 1;
    }
    // The leading 1, if there is one, adds itself to the exponent, and so
    // does a carry.
    q += (u64)(unsigned int)(biased - 1) << mbits;
    rest = q >> mbits;
    if ((unsigned int)rest == 2 * emax + 1 || ((unsigned int)rest == 0 && more)) {
        errno = ERANGE;
    }
    return q;
}


static int fpWord(const char *s, const char *word) {
    int n = 0;
    while (word[n]) {
        if ((s[n] | 0x20) != word[n]) return 0;
        n++;
    }
    return n;
}


// [e|p][+|-]digits after a number, or nothing at all.
static __attribute__((noinline)) long fpExponent(const char **sp, char mark) {
    const char *s = *sp;
    int  neg;
    long e = 0;
    if ((*s | 0x20) != mark) return 0;
    s++;
    neg = *s == '-';
    if (*s == '-' || *s == '+') s++;
    if (*s < '0' || *s > '9') return 0;
    while (*s >= '0' && *s <= '9') {
        if (e < 1000000L) e = e * 10 + (*s - '0');
        s++;
    }
    *sp = s;
    return neg ? -e : e;
}


static int fpHexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}


static u64 fpParseHex(const char **sp, int single) {
    const char *s = *sp;
    u64  m = 0;
    long e = 63;            // the exponent of m's bit 63
    int  more = 0;
    int  point = 0;
    for (;; s++) {
        int d;
        if (*s == '.' && !point) {
            point = 1;
            continue;
        }
        d = fpHexDigit(*s);
        if (d < 0) break;
        if ((unsigned int)(m >> 48) >> 12) {
            if (d) more = 1;
            if (!point) e += 4;
        } else {
            m = (m << 4) | (unsigned int)d;
            if (point) e -= 4;
        }
    }
    e += fpExponent(&s, 'p');
    *sp = s;
    if (m == 0) return 0;
    while (!((unsigned int)(m >> 48) & 0x8000u)) {
        m <<= 1;
        e--;
    }
    return fpRound(m, e, more, single);
}


static u64 fpParseDec(const char **sp, int single) {
    static const unsigned int kPow10[5] = { 1, 10, 100, 1000, 10000 };
    const char *s = *sp;
    unsigned int  w[FP_WORDS];
    unsigned int  chunk = 0;    // up to 4 digits not in w yet
    int  have  = 0;
    int  n     = 0;             // words in w
    int  kept  = 0;             // digits taken, from the first that is not 0
    int  more  = 0;
    int  point = 0;
    long e10   = 0;
    long e;
    u64  m;
    unsigned int next;
    int  i;
    for (;; s++) {
        char c = *s;
        if (c == '.' && !point) {
            point = 1;
            continue;
        }
        if (c < '0' || c > '9') break;
        if (kept == FP_DIGITS) {
            if (c != '0') more = 1;
            if (!point) e10++;
            continue;
        }
        if (point) e10--;
        if (kept == 0 && c == '0') continue;
        kept++;
        chunk = chunk * 10 + (unsigned int)(c - '0');
        if (++have == 4) {
            n = bigMulAdd(w, n, 10000, chunk);
            have = chunk = 0;
        }
    }
    e10 += fpExponent(&s, 'e');
    *sp = s;
    if (kept == 0) return 0;
    // The value is at least 10^(kept + e10 - 1) and below 10^(kept + e10).
    if (kept + e10 > 310 || kept + e10 < -324) {
        return fpRound(1ULL << 63, kept + e10 > 0 ? 5000 : -5000, 1, single);
    }
    n = bigMulAdd(w, n, kPow10[have], chunk);
    e = 0;
    i = (int)e10;
    if (i < 0) {
        // Room for a quotient of at least 64 bits; 27/128 words a digit.
        int up = (int)(((long)-i * 27) >> 7) + 6 - n;
        int k  = (-i + 3) >> 2;             // that many divisions by 10000
        n = bigMulAdd(w, n, kPow10[4 * k + i], 0);
        if (up > 0) {
            int j;
            for (j = n - 1; j >= 0; j--) w[j + up] = w[j];
            for (j = 0; j < up; j++) w[j] = 0;
            n += up;
            e = -16L * up;
        }
        while (k-- > 0) {
            if (bigDiv10000(w, n)) more = 1;
            if (w[n - 1] == 0) n--;
        }
    } else {
        for (; i >= 4; i -= 4) n = bigMulAdd(w, n, 10000, 0);
        n = bigMulAdd(w, n, kPow10[i], 0);
    }
    // The top 64 bits.
    e += 16L * n - 1;
    m = 0;
    for (i = 0; i < 4; i++) m = (m << 16) | (--n >= 0 ? w[n] : 0u);
    next = --n >= 0 ? w[n] : 0u;
    while (!((unsigned int)(m >> 48) & 0x8000u)) {
        m = (m << 1) | (next >> 15);
        next <<= 1;
        e--;
    }
    if (next) more = 1;
    while (--n >= 0) {
        if (w[n]) more = 1;
    }
    return fpRound(m, e, more, single);
}


static u64 fpParse(const char *nptr, char **endptr, int single, int *neg) {
    const char *s = nptr;
    u64 inf = single ? 0x7F800000ULL : 0x7FF0000000000000ULL;
    u64 r;
    while (isspace(*s)) s++;
    *neg = *s == '-';
    if (*s == '-' || *s == '+') s++;
    const char *d = s;
    if (s[0] == '0' && (s[1] | 0x20) == 'x' &&
        fpHexDigit(s[2] == '.' ? s[3] : s[2]) >= 0) {
        s += 2;
        r = fpParseHex(&s, single);
    } else if ((d[*d == '.'] >= '0' && d[*d == '.'] <= '9')) {
        r = fpParseDec(&s, single);
    } else if (fpWord(s, "inf")) {
        s += 3;
        s += fpWord(s, "inity");
        r = inf;
    } else if (fpWord(s, "nan")) {
        s += 3;
        if (*s == '(') {
            d = s + 1;
            while (fpHexDigit(*d) >= 0 || *d == '_' ||
                   ((*d | 0x20) >= 'a' && (*d | 0x20) <= 'z')) d++;
            if (*d == ')') s = d + 1;
        }
        r = inf | (inf >> 1);               // the quiet bit and an exponent bit
    } else {
        s = nptr;
        *neg = 0;
        r = 0;
    }
    if (endptr) *endptr = (char *)s;
    return r;
}


// strtod parses [whitespace][+|-] and then <digits>[.digits][e[+|-]<digits>],
// 0x<hex digits>[.hex digits][p[+|-]<digits>], inf[inity] or nan[(chars)].
double strtod(const char *nptr, char **endptr) {
    int    neg;
    double v;
    u64    b = fpParse(nptr, endptr, 0, &neg);
    if (neg) b |= 0x8000000000000000ULL;
    __builtin_memcpy(&v, &b, 8);
    return v;
}


float strtof(const char *nptr, char **endptr) {
    int           neg;
    float         v;
    unsigned long b = (unsigned long)fpParse(nptr, endptr, 1, &neg);
    if (neg) b |= 0x80000000UL;
    __builtin_memcpy(&v, &b, 4);
    return v;
}


double atof(const char *s) {
    return strtod(s, 0);
}
