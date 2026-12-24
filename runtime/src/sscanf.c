// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// sscanf / fscanf — minimal scanf family for the W65816 runtime.
// Format directives:
//   %d %u    decimal; %i also takes 0x and 0 prefixes; %x %X %p hex ("0x"
//            optional); %o octal.  All take a sign.
//   %f %e %g %a  a number as strtod takes it, inf and nan too: a float, a
//            double with l, a long double with L
//   %s       a word; %c characters, one or the width's number of them (no
//            terminator); %[...] %[^...] characters of a set, with ranges
//   %n       characters read so far (not counted as a conversion)
//   %%       literal %
// Between the % and the letter: * (read, not stored), a maximum width, and
// hh, h, l, z, t or j (j is 32 bits, as intmax_t is no wider here in printf).
// Whitespace in format matches zero or more whitespace chars in input.
// Not supported: ll (64 bits); it stops the scan as a mismatch does, storing
// nothing.
// strtod takes 10 KB.  stdio.h calls the __i functions at the end instead when
// the format is a literal that cannot have a floating conversion.
// One character at a time is looked at, so a FILE is left just past what was
// used: the one that ended a number or word is pushed back.
// The result is the number of items stored, or -1 if the input ended before
// the first conversion.

#include <stdio.h>
#include <stdarg.h>

extern int isspace(int);


// Where the characters come from.  The next one is only fetched when it is
// needed: scanf must not wait for a key it has no use for.
#define UNREAD (-2)
typedef struct Input {
    int (*get)(struct Input *in);   // the next character, or -1 at the end
    const void *from;               // a string or a FILE
    int  next;                      // looked at but not used, or UNREAD
    long used;
} Input;


static int peek(Input *in) {
    if (in->next == UNREAD) in->next = in->get(in);
    return in->next;
}


static void take(Input *in) {
    in->next = UNREAD;
    in->used++;
}


static int skipSpace(Input *in) {
    int c;
    while ((c = peek(in)) >= 0 && isspace(c)) take(in);
    return c;
}


// Is c one of the characters between set and end (a %[ ]'s)?
static int inSet(const char *set, const char *end, int c) {
    int negate = 0, found = 0;
    if (*set == '^') { negate = 1; set++; }
    while (set < end) {
        if (set + 2 < end && set[1] == '-') {
            if (c >= (unsigned char)set[0] &&
                c <= (unsigned char)set[2])
                found = 1;
            set += 3;
        } else {
            if (c == (unsigned char)*set) found = 1;
            set++;
        }
    }
    return found != negate;
}


static int digitOf(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 99;
}


// What a length modifier says of a number's size
enum { SIZE_CHAR, SIZE_SHORT, SIZE_INT, SIZE_LONG, SIZE_LLONG, SIZE_LDBL };


static void store(void *out, int size, unsigned long v) {
    if (size == SIZE_LONG)       *(unsigned long *)out = v;
    else if (size == SIZE_CHAR)  *(unsigned char *)out = (unsigned char)v;
    else if (size == SIZE_SHORT) *(unsigned short *)out = (unsigned short)v;
    else                         *(unsigned int *)out = (unsigned int)v;
}


extern double strtod(const char *s, char **end);
extern float  strtof(const char *s, char **end);

// The digits kept, as many as strtod looks at (FP_DIGITS in strtol.c).  Of any
// after these it only matters whether one is not 0.
#define KEEP 772

// Take the letters of word (lower case) in either case.
static int takeWord(Input *in, int *width, const char *word) {
    for (; *word; word++) {
        if (*width == 0 || (peek(in) | 0x20) != *word) return 0;
        take(in); --*width;
    }
    return 1;
}


// Read a floating number and write it to buf, the digits first and then the
// exponent, for strtod to work out: a FILE can be read only once, and only
// one character can go back.  So "1e+" is a mismatch, not a 1 with the rest
// left over.  Returns 0 for a mismatch.
static int scanFloat(Input *in, int width, char *buf) {
    int c = peek(in);
    if (c == '+' || c == '-') {
        *buf++ = (char)c;
        take(in); width--;
        c = width ? peek(in) : -1;
    }
    if ((c | 0x20) == 'i') {
        if (!takeWord(in, &width, "inf")) return 0;
        if (width && (peek(in) | 0x20) == 'i' && !takeWord(in, &width, "inity")) return 0;
        buf[0] = 'i'; buf[1] = 'n'; buf[2] = 'f'; buf[3] = 0;
        return 1;
    }
    if ((c | 0x20) == 'n') {
        if (!takeWord(in, &width, "nan")) return 0;
        if (width && peek(in) == '(') {
            do {
                take(in); width--;
                c = width ? peek(in) : -1;
            } while (c == '_' || digitOf(c) < 10 ||
                     ((c | 0x20) >= 'a' && (c | 0x20) <= 'z'));
            if (c != ')') return 0;
            take(in);
        }
        buf[0] = 'n'; buf[1] = 'a'; buf[2] = 'n'; buf[3] = 0;
        return 1;
    }
    int  base = 10, digits = 0, kept = 0, point = 0, rest = 0;
    long exp = 0;           // what the digits are to be scaled by
    if (c == '0') {
        take(in); width--; digits = 1;
        if (width && (peek(in) | 0x20) == 'x') {
            take(in); width--; digits = 0;
            base = 16;
            *buf++ = '0'; *buf++ = 'x';
        }
    }
    for (; width; width--) {
        c = peek(in);
        if (c == '.' && !point) {
            point = 1;
        } else {
            if (digitOf(c) >= base) break;
            digits = 1;
            if (kept == KEEP) {
                if (c != '0') rest = 1;
                if (!point) exp++;
            } else {
                if (kept || c != '0') buf[kept++] = (char)c;
                if (point) exp--;
            }
        }
        take(in);
    }
    if (!digits) return 0;
    buf += kept;
    if (!kept) { *buf++ = '0'; exp = 0; }
    if (rest) { *buf++ = '1'; exp--; }
    if (base == 16) exp *= 4;
    if (width && (peek(in) | 0x20) == (base == 16 ? 'p' : 'e')) {
        long e = 0;
        int  neg = 0;
        take(in); width--;
        c = width ? peek(in) : -1;
        if (c == '+' || c == '-') { neg = (c == '-'); take(in); width--; }
        for (digits = 0; width && (c = digitOf(peek(in))) < 10; width--) {
            if (e < 1000000) e = e * 10 + c;
            take(in);
            digits = 1;
        }
        if (!digits) return 0;
        exp += neg ? -e : e;
    }
    // Any exponent past these gives 0 or infinity with at most KEEP digits.
    if (exp > 9999)  exp = 9999;
    if (exp < -9999) exp = -9999;
    *buf++ = (base == 16) ? 'p' : 'e';
    int e = (int)exp;
    if (e < 0) { *buf++ = '-'; e = -e; }
    for (int unit = 1000; unit; unit /= 10) {
        *buf++ = (char)('0' + e / unit % 10);
    }
    *buf = 0;
    return 1;
}


// Convert and store at out, unless that is 0.  Not inlined: only a program
// that reads a floating number needs stack for the buffer.
static __attribute__((noinline)) int readFloat(Input *in, int width, int size,
                                               void *out) {
    char buf[KEEP + 12];        // sign, 0x, a digit, p-9999 and the NUL
    if (!scanFloat(in, width, buf)) return 0;
    if (!out) return 1;
    if (size == SIZE_LONG)      *(double *)out = strtod(buf, 0);
    else if (size == SIZE_LDBL) *(long double *)out = strtod(buf, 0);
    else                        *(float *)out = strtof(buf, 0);
    return 1;
}


// Only through a pointer, so that the __i functions do not link readFloat.
typedef int (*FloatFn)(Input *in, int width, int size, void *out);

static int scan(Input *in, FloatFn floatFn, const char *fmt, va_list ap) {
    int matched = 0;        // items stored
    int converted = 0;      // conversions done, the %* ones too
    for (; *fmt; fmt++) {
        if (isspace((unsigned char)*fmt)) {
            skipSpace(in);
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%') {
            int c = (*fmt == '%') ? (fmt++, skipSpace(in)) : peek(in);
            if (c < 0) goto ended;
            if (c != (unsigned char)*fmt) break;
            take(in);
            continue;
        }
        fmt++;
        int skip = 0, width = 0, size = SIZE_INT;
        if (*fmt == '*') { skip = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == 'h') {
            size = SIZE_SHORT; fmt++;
            if (*fmt == 'h') { size = SIZE_CHAR; fmt++; }
        } else if (*fmt == 'l') {
            size = SIZE_LONG; fmt++;
            if (*fmt == 'l') { size = SIZE_LLONG; fmt++; }
        } else if (*fmt == 'z' || *fmt == 't' || *fmt == 'j') {
            size = SIZE_LONG; fmt++;
        } else if (*fmt == 'L') {
            size = SIZE_LDBL; fmt++;
        }
        char spec = *fmt;
        if (spec == 0 || size == SIZE_LLONG) break;
        if (spec == 'n') {
            if (!skip) store(va_arg(ap, void *), size, (unsigned long)in->used);
            continue;
        }
        int isText = (spec == 's' || spec == 'c' || spec == '[');
        int c = (spec != 'c' && spec != '[') ? skipSpace(in) : peek(in);
        if (c < 0) goto ended;
        if (isText) {
            const char *set = fmt + 1, *end = set;
            if (spec == '[') {
                if (*end == '^') end++;
                if (*end == ']') end++;     // a ] first is one of the set
                while (*end && *end != ']') end++;
                if (!*end) break;
                fmt = end;
            }
            if (width == 0) width = (spec == 'c') ? 1 : 0x7FFF;
            char *out = skip ? (char *)0 : va_arg(ap, char *);
            int n = 0;
            while (n < width && (c = peek(in)) >= 0) {
                if (spec == 's' && isspace(c)) break;
                if (spec == '[' && !inSet(set, end, c)) break;
                if (out) *out++ = (char)c;
                take(in); n++;
            }
            if (n == 0) break;
            if (spec == 'c' && n < width) goto ended;
            if (spec != 'c' && out) *out = 0;
        } else if ((spec | 0x20) == 'a' ||
                   ((spec | 0x20) >= 'e' && (spec | 0x20) <= 'g')) {
            if (!floatFn || !floatFn(in, width ? width : 0x7FFF, size,
                                     skip ? (void *)0 : va_arg(ap, void *))) break;
        } else {
            int base = 10, neg = 0, digits = 0;
            if (spec == 'x' || spec == 'X' || spec == 'p') base = 16;
            else if (spec == 'o') base = 8;
            else if (spec == 'i') base = 0;
            else if (spec != 'd' && spec != 'u') break;
            if (spec == 'p') size = SIZE_LONG;
            if (width == 0) width = 0x7FFF;
            if (c == '+' || c == '-') { neg = (c == '-'); take(in); width--; }
            if ((base == 0 || base == 16) && width > 0 && peek(in) == '0') {
                take(in); width--; digits = 1;
                if (width > 0 && ((c = peek(in)) == 'x' || c == 'X')) {
                    take(in); width--; digits = 0;      // some must follow
                    base = 16;
                }
                if (base == 0) base = 8;
            }
            if (base == 0) base = 10;
            unsigned long v = 0;
            while (width > 0) {
                int d = digitOf(peek(in));
                if (d >= base) break;
                v = v * (unsigned long)base + (unsigned long)d;
                take(in); width--; digits = 1;
            }
            if (!digits) break;
            if (neg) v = 0UL - v;
            if (!skip) store(va_arg(ap, void *), size, v);
        }
        converted = 1;
        if (!skip) matched++;
    }
    return matched;
ended:
    return converted ? matched : -1;
}


static int getStr(Input *in) {
    const char *s = (const char *)in->from;
    int c = (unsigned char)*s;
    if (c == 0) return -1;
    in->from = s + 1;
    return c;
}


static int getFile(Input *in) {
    return fgetc((FILE *)in->from);
}


static int scanStr(const char *str, FloatFn floatFn, const char *fmt, va_list ap) {
    Input in = { getStr, str, UNREAD, 0 };
    return scan(&in, floatFn, fmt, ap);
}


static int scanFile(FILE *f, FloatFn floatFn, const char *fmt, va_list ap) {
    if (!f) return -1;
    Input in = { getFile, f, UNREAD, 0 };
    int r = scan(&in, floatFn, fmt, ap);
    if (in.next >= 0) ungetc(in.next, f);
    return r;
}


int vsscanf(const char *str, const char *fmt, va_list ap) {
    return scanStr(str, readFloat, fmt, ap);
}


int vfscanf(FILE *f, const char *fmt, va_list ap) {
    return scanFile(f, readFloat, fmt, ap);
}


int vscanf(const char *fmt, va_list ap) {
    return scanFile(stdin, readFloat, fmt, ap);
}


#define VARIADIC(call) \
    va_list ap;        \
    va_start(ap, fmt); \
    int r = call;      \
    va_end(ap);        \
    return r

int (sscanf)(const char *str, const char *fmt, ...)    { VARIADIC(scanStr(str, readFloat, fmt, ap)); }
int (fscanf)(FILE *f, const char *fmt, ...)            { VARIADIC(scanFile(f, readFloat, fmt, ap)); }
int (scanf)(const char *fmt, ...)                      { VARIADIC(scanFile(stdin, readFloat, fmt, ap)); }
int __isscanf(const char *str, const char *fmt, ...)   { VARIADIC(scanStr(str, 0, fmt, ap)); }
int __ifscanf(FILE *f, const char *fmt, ...)           { VARIADIC(scanFile(f, 0, fmt, ap)); }
int __iscanf(const char *fmt, ...)                     { VARIADIC(scanFile(stdin, 0, fmt, ap)); }
