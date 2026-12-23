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

extern double pow(double, double);   // for 10^N scaling


// strtod parses [whitespace][+|-]<digits>[.digits][e|E[+|-]<digits>].
// Pure-double accumulation; precision degrades for very long inputs but
// sufficient for typical config / data parsing.
double strtod(const char *nptr, char **endptr) {
    const char *s = nptr;
    while (isspace(*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;

    double whole = 0.0;
    int saw_digit = 0;
    while (*s >= '0' && *s <= '9') {
        whole = whole * 10.0 + (double)(*s - '0');
        s++;
        saw_digit = 1;
    }
    double frac = 0.0;
    double scale = 1.0;
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            frac = frac * 10.0 + (double)(*s - '0');
            scale *= 10.0;
            s++;
            saw_digit = 1;
        }
    }
    if (!saw_digit) {
        if (endptr) *endptr = (char *)nptr;
        return 0.0;
    }
    double v = whole + frac / scale;
    if (*s == 'e' || *s == 'E') {
        const char *eMark = s;
        s++;
        int eNeg = 0;
        if (*s == '-') { eNeg = 1; s++; }
        else if (*s == '+') s++;
        if (*s < '0' || *s > '9') {
            // No exponent digits — leave 'e' unconsumed.
            s = eMark;
        } else {
            int e = 0;
            while (*s >= '0' && *s <= '9') {
                e = e * 10 + (*s - '0');
                s++;
            }
            v *= pow(10.0, eNeg ? -e : e);
        }
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -v : v;
}


float strtof(const char *nptr, char **endptr) {
    return (float)strtod(nptr, endptr);
}


double atof(const char *s) {
    return strtod(s, 0);
}
