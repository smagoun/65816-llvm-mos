// sscanf — minimal subset for the W65816 runtime.
// Supports format directives:
//   %d / %i  signed int (decimal)
//   %u       unsigned int (decimal)
//   %x %X    unsigned int (hex; "0x" prefix optional)
//   %o       unsigned int (octal)
//   %ld %lu %lx  long-int variants (32-bit)
//   %s       whitespace-terminated string into char*
//   %c       single char into char*
//   %%       literal %
// Whitespace in the format matches zero or more whitespace chars
// in the input. Returns the number of successful conversions or
// EOF (-1) if input ends before any match.

typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, ty)     __builtin_va_arg(ap, ty)
#define va_end(ap)         __builtin_va_end(ap)

extern int isspace(int);

// Skip leading whitespace, return the first non-space char ptr.
static const char *skipWs(const char *s) {
    while (*s && isspace(*s)) s++;
    return s;
}

// Parse an unsigned integer in the given base. Updates *pp to the
// first unconsumed char. Returns 1 if any digit was consumed, else 0.
static int parseUL(const char **pp, int base, unsigned long *out) {
    const char *p = *pp;
    unsigned long v = 0;
    int saw = 0;
    while (*p) {
        int c = *p, d;
        if (c >= '0' && c <= '9')      d = c - '0';
        else if (c >= 'a' && c <= 'z') d = 10 + c - 'a';
        else if (c >= 'A' && c <= 'Z') d = 10 + c - 'A';
        else break;
        if (d < 0 || d >= base) break;
        v = v * (unsigned long)base + (unsigned long)d;
        saw = 1;
        p++;
    }
    *pp = p;
    *out = v;
    return saw;
}

int vsscanf(const char *str, const char *fmt, va_list ap) {
    int matched = 0;
    const char *s = str;
    while (*fmt) {
        if (isspace(*fmt)) {
            // Whitespace in format: skip 0+ whitespace in input.
            while (*fmt && isspace(*fmt)) fmt++;
            s = skipWs(s);
            continue;
        }
        if (*fmt != '%') {
            if (*s != *fmt) break;
            fmt++; s++;
            continue;
        }
        fmt++;
        if (*fmt == 0) break;
        // Long modifier?
        int isLong = 0;
        if (*fmt == 'l') { isLong = 1; fmt++; if (*fmt == 0) break; }
        char spec = *fmt;

        if (spec == '%') {
            if (*s != '%') break;
            s++; fmt++; continue;
        }
        if (spec == 'c') {
            char *out = va_arg(ap, char *);
            if (!*s) break;
            *out = *s++;
            matched++;
            fmt++;
            continue;
        }
        if (spec == 's') {
            char *out = va_arg(ap, char *);
            s = skipWs(s);
            if (!*s) break;
            int n = 0;
            while (*s && !isspace(*s)) { *out++ = *s++; n++; }
            *out = 0;
            if (n) matched++;
            fmt++;
            continue;
        }
        // Numeric conversions: skip whitespace first.
        s = skipWs(s);
        int neg = 0;
        if ((spec == 'd' || spec == 'i') && (*s == '+' || *s == '-')) {
            neg = (*s == '-');
            s++;
        }
        int base = 10;
        if (spec == 'x' || spec == 'X') base = 16;
        else if (spec == 'o') base = 8;
        else if (spec == 'i') {
            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
                base = 16; s += 2;
            } else if (s[0] == '0') {
                base = 8;
            }
        }
        if ((spec == 'x' || spec == 'X') && s[0] == '0' &&
            (s[1] == 'x' || s[1] == 'X')) s += 2;
        unsigned long v;
        if (!parseUL(&s, base, &v)) break;
        if (isLong) {
            if (spec == 'd' || spec == 'i') {
                long *out = va_arg(ap, long *);
                *out = neg ? -(long)v : (long)v;
            } else {
                unsigned long *out = va_arg(ap, unsigned long *);
                *out = v;
            }
        } else {
            if (spec == 'd' || spec == 'i') {
                int *out = va_arg(ap, int *);
                *out = neg ? -(int)v : (int)v;
            } else {
                unsigned int *out = va_arg(ap, unsigned int *);
                *out = (unsigned int)v;
            }
        }
        matched++;
        fmt++;
    }
    if (matched == 0 && !*s) return -1;   // EOF: no chars consumed
    return matched;
}

int sscanf(const char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(str, fmt, ap);
    va_end(ap);
    return r;
}
