// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// sscanf / fscanf — minimal scanf family for the W65816 runtime.
// Format directives:
//   %d %u    decimal; %i also takes 0x and 0 prefixes; %x %X %p hex ("0x"
//            optional); %o octal.  All take a sign.
//   %s       a word; %c characters, one or the width's number of them (no
//            terminator); %[...] %[^...] characters of a set, with ranges
//   %n       characters read so far (not counted as a conversion)
//   %%       literal %
// Between the % and the letter: * (read, not stored), a maximum width, and
// hh, h, l, z, t or j (j is 32 bits, as intmax_t is no wider here in printf).
// Whitespace in format matches zero or more whitespace chars in input.
// Not supported: ll (64 bits) and the floating conversions; they stop the
// scan as a mismatch does, storing nothing.
// The result is the number of items stored, or -1 if the input ended before
// the first conversion.

#include <stdio.h>
#include <stdarg.h>

extern int isspace(int);
extern int fgetc(FILE *);
extern int ungetc(int, FILE *);


// ---- string-source variant ----


static const char *skipWsStr(const char *s) {
    while (*s && isspace(*s)) s++;
    return s;
}


// Is c one of the characters between set and end (a %[ ]'s)?
static int inSet(const char *set, const char *end, char c) {
    int negate = 0, found = 0;
    if (*set == '^') { negate = 1; set++; }
    while (set < end) {
        if (set + 2 < end && set[1] == '-') {
            if ((unsigned char)c >= (unsigned char)set[0] &&
                (unsigned char)c <= (unsigned char)set[2])
                found = 1;
            set += 3;
        } else {
            if (c == *set) found = 1;
            set++;
        }
    }
    return found != negate;
}


static int digitOf(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 99;
}


// What a length modifier says of a number's size
enum { SIZE_CHAR, SIZE_SHORT, SIZE_INT, SIZE_LONG, SIZE_LLONG };


static void store(void *out, int size, unsigned long v) {
    if (size == SIZE_LONG)       *(unsigned long *)out = v;
    else if (size == SIZE_CHAR)  *(unsigned char *)out = (unsigned char)v;
    else if (size == SIZE_SHORT) *(unsigned short *)out = (unsigned short)v;
    else                         *(unsigned int *)out = (unsigned int)v;
}


int vsscanf(const char *str, const char *fmt, va_list ap) {
    int matched = 0;        // items stored
    int converted = 0;      // conversions done, the %* ones too
    const char *s = str;
    for (; *fmt; fmt++) {
        if (isspace((unsigned char)*fmt)) {
            s = skipWsStr(s);
            continue;
        }
        if (*fmt == '%' && fmt[1] == '%') {
            fmt++;
            s = skipWsStr(s);
            if (!*s) goto ended;
            if (*s != '%') break;
            s++;
            continue;
        }
        if (*fmt != '%') {
            if (!*s) goto ended;
            if (*s != *fmt) break;
            s++;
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
        }
        char spec = *fmt;
        if (spec == 0 || size == SIZE_LLONG) break;
        if (spec == 'n') {
            if (!skip) store(va_arg(ap, void *), size, (unsigned long)(s - str));
            continue;
        }
        int isText = (spec == 's' || spec == 'c' || spec == '[');
        if (spec != 'c' && spec != '[') s = skipWsStr(s);
        if (!*s) goto ended;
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
            while (n < width && *s) {
                if (spec == 's' && isspace((unsigned char)*s)) break;
                if (spec == '[' && !inSet(set, end, *s)) break;
                if (out) *out++ = *s;
                s++; n++;
            }
            if (n == 0) break;
            if (spec == 'c' && n < width) goto ended;
            if (spec != 'c' && out) *out = 0;
        } else {
            int base = 10, neg = 0, digits = 0;
            if (spec == 'x' || spec == 'X' || spec == 'p') base = 16;
            else if (spec == 'o') base = 8;
            else if (spec == 'i') base = 0;
            else if (spec != 'd' && spec != 'u') break;
            if (spec == 'p') size = SIZE_LONG;
            if (width == 0) width = 0x7FFF;
            if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; width--; }
            if ((base == 0 || base == 16) && width > 1 && s[0] == '0' &&
                (s[1] == 'x' || s[1] == 'X')) {
                base = 16; s += 2; width -= 2;
            }
            if (base == 0) base = (*s == '0') ? 8 : 10;
            unsigned long v = 0;
            while (width > 0) {
                int d = digitOf(*s);
                if (d >= base) break;
                v = v * (unsigned long)base + (unsigned long)d;
                s++; width--; digits = 1;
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


int sscanf(const char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(str, fmt, ap);
    va_end(ap);
    return r;
}


// ---- file-source variant ----
//
// Bridge fscanf to vsscanf via a stack buffer.  Reads up to BUF-1
// bytes from the file (stopping at the first newline) into buf and
// runs vsscanf on it.  The trailing tail of buf is silently discarded
// — fine for single-line records, less so for streamed parsing.
//
// Why bridge instead of an inline vfscanf body: a from-scratch vfscanf
// hit a high-pressure regalloc bug where `fmt` got register-clobbered
// across fgetc/ungetc helper calls, exiting the outer loop after one
// conversion.  Re-using vsscanf side-steps the issue by keeping all
// the parsing in a single tight function.
#define VFSCANF_BUF 256
int vfscanf(FILE *f, const char *fmt, va_list ap) {
    char buf[VFSCANF_BUF];
    int n = 0;
    int c;
    int sawAny = 0;
    while (n < VFSCANF_BUF - 1) {
        c = fgetc(f);
        if (c < 0) break;
        sawAny = 1;
        buf[n++] = (char)c;
        if (c == '\n') break;
    }
    buf[n] = 0;
    if (!sawAny) return -1;
    int r = vsscanf(buf, fmt, ap);
    return r;
}


int fscanf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(f, fmt, ap);
    va_end(ap);
    return r;
}


extern FILE *stdin;


int vscanf(const char *fmt, va_list ap) {
    return vfscanf(stdin, fmt, ap);
}


int scanf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(stdin, fmt, ap);
    va_end(ap);
    return r;
}
