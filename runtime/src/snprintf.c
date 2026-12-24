// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Buffer-formatting siblings of printf — kept in their own translation
// unit so the shared writeXxx helpers don't have to take a function-
// pointer sink (indirect call cost on this target) and so adding the
// formatter to libc.c can't shift vprintf's branch distances out of
// range (per the strtol.c precedent).
//
// Functions:
//   int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
//   int snprintf (char *buf, size_t n, const char *fmt, ...);
//   int vsprintf (char *buf, const char *fmt, va_list ap);
//   int sprintf  (char *buf, const char *fmt, ...);
//   int __vformatTo(out, ctx, fmt, ap);    for printf and fprintf
//
// Format support:
//   conversions   %d %i %u %x %X %o %c %s %p %f %F %e %E %g %G %n %%
//   flags         - + (space) # 0
//   width         decimal or `*` (from va_arg int)
//   precision     .N or .*
//   length        hh, h, l, ll, j, z, t, L
//
// Floats are soft-double (double + float promote-to-double via va_arg).
// %f %e %g print the exact value of the double, rounded half to even, to
// any precision; see "Decimal floating point" below.  Hex-float (%a / %A) is
// fully supported: IEEE-754 double bits decoded into 4 u16 words (no
// i64 shift libcalls), emitted as `0x1.{13-hex}p{signed-decimal}` with
// glibc-style trailing-zero stripping when precision is unspecified.
// Subnormals canonicalize as `0x0.{mantissa}p-1022`.  Inf/NaN parity
// across %f / %F / %g / %G / %e / %E / %a / %A.  Multibyte / wide-char
// specifiers (%lc, %ls) fall through and emit `%lc` literally.
//
// Return value: number of characters that would have been written had
// the buffer been unbounded (C99 vsnprintf semantics), not just the
// number actually written.  This lets callers detect truncation.
//
// Sink state lives in file-static globals (gCur/gEnd/gTotal) rather
// than a per-call context.  Single-threaded use only, but that matches
// the rest of this runtime.

typedef unsigned long size_t;
typedef __builtin_va_list  va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, ty)     __builtin_va_arg(ap, ty)
#define va_end(ap)         __builtin_va_end(ap)

// Unbounded sink sentinel used by sprintf/vsprintf: the top of the 24-bit
// address space.  emit() compares whole pointers, bank included, so a
// sentinel in bank 0 ($FFFF) is below every buffer of a program loaded
// anywhere else, and sprintf then wrote nothing at all.  (Nor buf + N: a
// 64 KB offset lowers to a 16-bit one.)
#define SPRINTF_END_SENTINEL ((char *)0x00FFFFFFUL)


static char   *gCur;
static char   *gEnd;
static size_t  gTotal;

// __vformatTo only: gCur runs from gBase to gEnd, and what is there goes to
// gOut whenever it fills up.  gOut is 0 otherwise.
typedef void (*OutFn)(void *ctx, const char *p, int n);
static OutFn   gOut;
static void   *gOutCtx;
static char   *gBase;


// This file is about size, not speed: inlining everything into format made
// one 15 KB function.
#define NOINLINE __attribute__((noinline))

static NOINLINE void emit(char c) {
    if (gCur < gEnd) {
        *gCur++ = c;
        if (gCur == gEnd && gOut) {
            gOut(gOutCtx, gBase, (int)(gCur - gBase));
            gCur = gBase;
        }
    }
    gTotal++;
}


static void emitStr(const char *p) {
    if (!p) {
        p = "(null)";
    }
    while (*p) {
        emit(*p++);
    }
}


// ---- Number-to-buffer helpers (reverse order, returns digit count) -----

// Divide the n-word number w (least significant word first) by 10000 and
// return the remainder.  A 32-by-16-bit division per word, done with a
// multiplication: the runtime's 32- and 64-bit divisions go bit by bit.
static unsigned int divBy10000(unsigned int *w, int n) {
    unsigned int rem = 0;
    while (n-- > 0) {
        unsigned int lo = w[n];
        // (rem * 65536 + lo) / 10000 is rem * 6.5536 + lo / 10000.  53687
        // is 6.5536 * 2^13 rounded down, so q never comes out too big, and
        // it is at most 5 too small.
        unsigned int q =
            (unsigned int)(((unsigned long)rem * 53687u) >> 13) + (lo >> 14);
        rem = lo - q * 10000u;      // exact modulo 2^16, and below 2^16
        while (rem >= 10000u) {
            rem -= 10000u;
            q++;
        }
        w[n] = q;
    }
    return rem;
}


// The four decimal digits of v < 10000, most significant first.
static void fourDigits(unsigned int v, char *out) {
    char d = '0';
    while (v >= 1000u) { v -= 1000u; d++; }
    out[0] = d;
    d = '0';
    while (v >= 100u) { v -= 100u; d++; }
    out[1] = d;
    d = '0';
    while (v >= 10u) { v -= 10u; d++; }
    out[2] = d;
    out[3] = (char)('0' + v);
}


// uint64 -> decimal digits in reverse order.  buf must be >= 20 bytes
// (UINT64_MAX = 18446744073709551615 = 20 digits).
static int u64ToDec(unsigned long long v, char *buf) {
    unsigned int w[4];
    char four[4];
    int i = 0;
    int n = 4;
    __builtin_memcpy(w, &v, 8);
    for (;;) {
        while (n > 0 && w[n - 1] == 0) n--;
        if (n == 0) break;
        fourDigits(divBy10000(w, n), four);
        buf[i]     = four[3];
        buf[i + 1] = four[2];
        buf[i + 2] = four[1];
        buf[i + 3] = four[0];
        i += 4;
    }
    while (i > 0 && buf[i - 1] == '0') i--;
    if (i == 0) buf[i++] = '0';
    return i;
}


// uint64 -> hex digits in reverse order.  Returns digit count.  Buf
// must be >= 16 bytes (UINT64_MAX = 16 hex digits).
static int u64ToHex(unsigned long long n, int upper, char *buf) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int i = 0;
    if (n == 0) {
        buf[i++] = '0';
        return i;
    }
    while (n > 0) {
        buf[i++] = digits[n & 0xFull];
        n >>= 4;
    }
    return i;
}


// uint64 -> octal digits in reverse order.  Returns digit count.
static int u64ToOct(unsigned long long n, char *buf) {
    int i = 0;
    if (n == 0) {
        buf[i++] = '0';
        return i;
    }
    while (n > 0) {
        buf[i++] = (char)('0' + (n & 7ull));
        n >>= 3;
    }
    return i;
}


// Emit n copies of c (used for width / precision padding).
static NOINLINE void emitPad(int n, char c) {
    while (n-- > 0) emit(c);
}


// Emit a reversed buffer in forward order.
static NOINLINE void emitRev(const char *buf, int n) {
    while (n-- > 0) emit(buf[n]);
}


// ---- Integer formatting with full flag/width/prec/length surface ----

typedef struct {
    int leftAlign;   // '-'
    int signPlus;    // '+'
    int signSpace;   // ' '
    int altForm;     // '#'
    int zeroPad;     // '0'
    int width;
    int prec;        // -1 if unset
} Spec;


// Emit an integer with all the conversion flags.  `value` is the
// magnitude (always non-negative); `isNeg` says whether to prefix '-'.
// `base` is 8 / 10 / 16.  `upper` selects A-F vs a-f for base 16.
static void emitNumber(unsigned long long value,
                       int isSigned, int isNeg,
                       int base, int upper,
                       const Spec *s) {
    char buf[24];           // 64 bits are 22 octal digits, 23 with "#"
    int len;
    if (base == 16) {
        len = u64ToHex(value, upper, buf);
    } else if (base == 8) {
        len = u64ToOct(value, buf);
    } else {
        len = u64ToDec(value, buf);
    }
    // Zero to no places is no digits at all ("%#.0o" still has its 0).
    if (value == 0ull && s->prec == 0) len = 0;
    // Sign / alt-form prefix.
    char  prefix1 = 0;        // '-', '+', or ' '
    char  prefix2 = 0;        // 'x' / 'X' / '0' for # alt-form
    char  prefix0 = 0;        // '0' before the 'x' for hex alt
    if (isSigned) {
        if (isNeg)             prefix1 = '-';
        else if (s->signPlus)  prefix1 = '+';
        else if (s->signSpace) prefix1 = ' ';
    }
    if (s->altForm && base == 16 && value != 0ull) {
        prefix0 = '0';
        prefix2 = upper ? 'X' : 'x';
    } else if (s->altForm && base == 8 && (s->prec < 0 || s->prec < len + 1)) {
        // Octal alt-form: ensure leading 0.  Easiest: bump precision.
        if (len == 0 || buf[len - 1] != '0') {
            buf[len++] = '0';
        }
    }
    // Precision (min number of digits — left-pad with '0').
    int digitPad = 0;
    if (s->prec >= 0 && len < s->prec) {
        digitPad = s->prec - len;
    }
    int prefixLen = (prefix1 ? 1 : 0) + (prefix0 ? 1 : 0) + (prefix2 ? 1 : 0);
    int contentLen = prefixLen + digitPad + len;
    int fieldPad = s->width > contentLen ? s->width - contentLen : 0;
    // When zero-padding is requested AND no precision, the zero pad
    // counts toward digitPad (so '+' / sign goes first, then zeros,
    // then digits).  Precision specified disables zero pad per C99.
    if (s->zeroPad && !s->leftAlign && s->prec < 0) {
        digitPad += fieldPad;
        fieldPad = 0;
    }
    if (!s->leftAlign) {
        emitPad(fieldPad, ' ');
    }
    if (prefix1) emit(prefix1);
    if (prefix0) emit(prefix0);
    if (prefix2) emit(prefix2);
    emitPad(digitPad, '0');
    emitRev(buf, len);
    if (s->leftAlign) {
        emitPad(fieldPad, ' ');
    }
}


// Emit a string with width + precision honored (precision = max chars).
static NOINLINE void emitStrField(const char *p, const Spec *s) {
    if (!p) p = "(null)";
    int len = 0;
    while (p[len] && (s->prec < 0 || len < s->prec)) len++;
    int fieldPad = s->width > len ? s->width - len : 0;
    if (!s->leftAlign) emitPad(fieldPad, ' ');
    for (int i = 0; i < len; i++) emit(p[i]);
    if (s->leftAlign) emitPad(fieldPad, ' ');
}


// IEEE-754 double decoded into a sign bit + 11-bit exponent + four
// 16-bit mantissa words.  Mantissa is laid out LSB-first: m[0] is
// bits[15:0], m[1] bits[31:16], m[2] bits[47:32], m[3] bits[51:48]
// (only the low 4 bits of m[3] are used).  Reading the bits as 4 u16
// words avoids the >>52 / 12-bit-mask paths that drag i64 libcalls in.
#ifndef LLVM816_NO_FLOAT_PRINTF
typedef struct {
    unsigned short m[4];       // mantissa: low-to-high, m[3] only 4 LSBs
    unsigned short exp;        // 11-bit biased exponent (0..0x7FF)
    unsigned char  sign;       // 0 / 1
} DblBits;


static NOINLINE void decodeDouble(double v, DblBits *d) {
    unsigned short w[4];
    __builtin_memcpy(w, &v, 8);
    // Little-endian byte order: w[0] = bytes 0-1 (mantissa LSB),
    // w[3] = bytes 6-7 (sign + exp + mantissa MSB-nibble).
    d->m[0] = w[0];
    d->m[1] = w[1];
    d->m[2] = w[2];
    d->m[3] = (unsigned short)(w[3] & 0x000F);
    d->exp  = (unsigned short)((w[3] >> 4) & 0x07FF);
    d->sign = (unsigned char)((w[3] >> 15) & 1);
}


// If v is +/-Inf or NaN, emit the canonical glibc-style spelling and
// return 1.  Otherwise return 0 (caller continues with finite path).
// `upper` selects "INF"/"NAN" vs "inf"/"nan".  Width/left-align/space/
// '+' flags are honored exactly like glibc.
static int emitInfNan(const DblBits *d, int upper, const Spec *s) {
    if (d->exp != 0x7FF) {
        return 0;
    }
    int isNan = (d->m[0] | d->m[1] | d->m[2] | d->m[3]) != 0;
    const char *body = isNan ? (upper ? "NAN" : "nan")
                             : (upper ? "INF" : "inf");
    char prefix = 0;
    if (!isNan) {
        if (d->sign)          prefix = '-';
        else if (s->signPlus) prefix = '+';
        else if (s->signSpace)prefix = ' ';
    }
    int bodyLen   = 3;
    int total     = bodyLen + (prefix ? 1 : 0);
    int fieldPad  = s->width > total ? s->width - total : 0;
    // C99: zero-padding is undefined / ignored for Inf/NaN; glibc uses
    // spaces.  We follow glibc.
    if (!s->leftAlign) {
        emitPad(fieldPad, ' ');
    }
    if (prefix) {
        emit(prefix);
    }
    emitStr(body);
    if (s->leftAlign) {
        emitPad(fieldPad, ' ');
    }
    return 1;
}


// Emit %a / %A hex-float.  Local width/leftAlign/zeroPad handling --
// emitNumber's monolithic numeric body can only honor one prefix at a
// time, and hex-float needs prefix = sign + "0x" + content.  We do use
// emitNumber for the exponent tail (sign + decimal digits, no prefix).
//
// Format: [-]0x{H}.{F}p{SE} where H is 0 or 1, F is up to 13 hex digits
// (52 mantissa bits / 4), SE is signed decimal exponent.  Subnormals
// canonicalize as 0x0.{F}p-1022 (matching glibc).  Trailing-zero
// stripping for the fractional part fires when precision is unspecified.
static NOINLINE void emitHexFloat(double v, char spec, const Spec *s) {
    DblBits d;
    decodeDouble(v, &d);
    int upper = (spec == 'A');
    if (emitInfNan(&d, upper, s)) {
        return;
    }
    // Pull the 13 fractional hex nibbles of the mantissa (high-to-low).
    // The 52-bit mantissa = 13 hex digits.  All of n[0..12] are
    // FRACTIONAL nibbles; the integral digit (0 or 1) is implicit
    // (set by the exp == 0 subnormal-vs-zero split below).
    // n[0] is the most significant nibble (m[3] LSBs); n[12] is the
    // least significant nibble (m[0] LSBs).
    unsigned char n[13];
    n[0]  = (unsigned char)(d.m[3] & 0x0F);
    n[1]  = (unsigned char)((d.m[2] >> 12) & 0x0F);
    n[2]  = (unsigned char)((d.m[2] >>  8) & 0x0F);
    n[3]  = (unsigned char)((d.m[2] >>  4) & 0x0F);
    n[4]  = (unsigned char)( d.m[2]        & 0x0F);
    n[5]  = (unsigned char)((d.m[1] >> 12) & 0x0F);
    n[6]  = (unsigned char)((d.m[1] >>  8) & 0x0F);
    n[7]  = (unsigned char)((d.m[1] >>  4) & 0x0F);
    n[8]  = (unsigned char)( d.m[1]        & 0x0F);
    n[9]  = (unsigned char)((d.m[0] >> 12) & 0x0F);
    n[10] = (unsigned char)((d.m[0] >>  8) & 0x0F);
    n[11] = (unsigned char)((d.m[0] >>  4) & 0x0F);
    n[12] = (unsigned char)( d.m[0]        & 0x0F);
    // Determine integral hex digit + biased-to-unbiased exponent.
    // C99 canonical: normal -> 1.fp{e-1023}, subnormal -> 0.fp-1022,
    // zero -> 0x0p+0 (glibc prints with prec digits if requested).
    char  integral;            // '0' or '1'
    int   expVal;              // exponent of 2 (already accounting for the
                               // implicit-1 / subnormal split)
    int   zero = (d.exp == 0)
              && (d.m[0] | d.m[1] | d.m[2] | d.m[3]) == 0;
    if (d.exp == 0) {
        integral = '0';
        expVal   = zero ? 0 : -1022;   // subnormals all share -1022
    } else {
        integral = '1';
        expVal   = (int)d.exp - 1023;
    }
    // Decide how many fractional hex digits to emit.  fracLen is the
    // count of nibbles to emit from n[0..fracLen-1].  When prec is
    // unspecified (s->prec < 0): emit exact representation, strip
    // trailing zeros (glibc style).  Otherwise: emit `prec` digits
    // (zero-pad or round if needed).
    int fracLen;
    if (s->prec < 0) {
        // Trailing-zero strip: find the largest index < 13 with a
        // non-zero nibble; fracLen = (idx + 1).  If all zero,
        // fracLen = 0.
        fracLen = 13;
        while (fracLen > 0 && n[fracLen - 1] == 0) {
            fracLen--;
        }
    } else if (s->prec > 13) {
        fracLen = 13;  // We have at most 13 nibbles of real data;
                       // pad below with '0' up to s->prec.
    } else {
        fracLen = s->prec;
        // Round-half-even at fracLen.  When fracLen < 13, the first
        // discarded nibble is n[fracLen].  Half = 8.  Round up if >8;
        // round to even on exactly 8 with no remainder; round down if <8.
        if (fracLen < 13) {
            int round = 0;
            unsigned char first = n[fracLen];
            if (first > 8) {
                round = 1;
            } else if (first == 8) {
                // Any remaining non-zero nibble after first -> round up.
                int sticky = 0;
                for (int i = fracLen + 1; i < 13; i++) {
                    if (n[i] != 0) { sticky = 1; break; }
                }
                if (sticky) {
                    round = 1;
                } else {
                    // Half: round to even (last kept nibble even -> down).
                    unsigned char last = (fracLen > 0) ? n[fracLen - 1]
                                                      : (unsigned char)(integral - '0');
                    round = (last & 1);
                }
            }
            if (round) {
                int i = fracLen - 1;
                while (i >= 0) {
                    n[i] = (unsigned char)((n[i] + 1) & 0x0F);
                    if (n[i] != 0) break;
                    i--;
                }
                if (i < 0) {
                    // Carry propagated into the integral digit.  glibc
                    // does NOT re-normalize on overflow here: `%.0a` of
                    // 1.5 (0x1.8p+0) emits `0x2p+0`, not `0x1p+1`.  We
                    // match that.  Subnormal rounding up to 0x1 keeps
                    // the -1022 exponent (subnormal-to-smallest-normal).
                    unsigned char ih = (unsigned char)(integral - '0');
                    ih = (unsigned char)(ih + 1);
                    integral = (char)('0' + ih);
                }
            }
        }
    }
    // Build the body in a local buffer so we can apply width padding
    // without reusing emitNumber's prefix logic.  Body layout:
    //   [sign] 0x H . F p SE
    // Worst case: sign(1) + "0x"(2) + integral(1) + "."(1) +
    //             13 hex digits + "p"(1) + sign(1) + 5 decimal = 25.
    // We allow up to 32 to give the prec>13 padding case headroom.
    char body[40];
    int  bi = 0;
    if      (d.sign)        body[bi++] = '-';
    else if (s->signPlus)   body[bi++] = '+';
    else if (s->signSpace)  body[bi++] = ' ';
    body[bi++] = '0';
    body[bi++] = upper ? 'X' : 'x';
    body[bi++] = integral;
    // The '.' is emitted IFF we will emit at least one fractional digit
    // OR alt-form is set (# forces the radix point).
    int emitDot = (fracLen > 0) || (s->prec > 0) || s->altForm;
    if (emitDot) {
        body[bi++] = '.';
    }
    {
        const char *digits = upper ? "0123456789ABCDEF"
                                   : "0123456789abcdef";
        int written = 0;
        for (int i = 0; i < fracLen && i < 13; i++) {
            body[bi++] = digits[n[i]];
            written++;
        }
        // Zero-pad up to s->prec when prec exceeds available nibbles.
        if (s->prec > written) {
            int pad = s->prec - written;
            while (pad-- > 0) {
                body[bi++] = '0';
            }
        }
    }
    body[bi++] = upper ? 'P' : 'p';
    // Exponent: ALWAYS prints a sign ('+' or '-') and at least one digit.
    int  eAbs = expVal < 0 ? -expVal : expVal;
    char ebuf[8];                                  // up to 4-5 digits
    int  elen = u64ToDec((unsigned long long)eAbs, ebuf);
    body[bi++] = (expVal < 0) ? '-' : '+';
    while (elen-- > 0) {
        body[bi++] = ebuf[elen];
    }
    // Field-width + zero-pad logic (local, NOT via emitNumber).
    int contentLen = bi;
    int fieldPad   = s->width > contentLen ? s->width - contentLen : 0;
    if (s->zeroPad && !s->leftAlign) {
        // Zero pad goes BETWEEN the "0x" prefix (incl. any sign) and
        // the integral digit, matching glibc / C99 for %a.
        int prefixEnd = 0;
        if (body[0] == '-' || body[0] == '+' || body[0] == ' ') {
            prefixEnd = 3;  // sign + 0x
        } else {
            prefixEnd = 2;  // 0x
        }
        // Emit the leading prefix, then the zeros, then the rest.
        for (int i = 0; i < prefixEnd; i++) emit(body[i]);
        emitPad(fieldPad, '0');
        for (int i = prefixEnd; i < bi; i++) emit(body[i]);
        return;
    }
    if (!s->leftAlign) {
        emitPad(fieldPad, ' ');
    }
    for (int i = 0; i < bi; i++) emit(body[i]);
    if (s->leftAlign) {
        emitPad(fieldPad, ' ');
    }
}


// ---- Decimal floating point: %f %e %g --------------------------------
//
// The digits are exact.  A double is an integer times a power of two, so
// its integer part is a binary integer of up to 64 words and its fraction
// a binary fraction of up to 68.  Dividing the first by 10000 again and
// again gives its digits from the right, four at a time; multiplying the
// second by 10000 gives its digits from the left.  An ordinary number
// takes a few words.  Only very large or very small ones are slow.

#define DEC_WORDS  68
#define DEC_DIGITS 344      // 64 words * 5 digits for an integer, and some

typedef struct {
    char *d;                // the digits, as characters
    int   n;                // how many; those that follow are 0
    int   point;            // the decimal point goes before d[point]
} Decimal;


// Multiply the fraction w[0..n-1] (most significant word last) by 10000 and
// return the integer that comes out at the top.
static unsigned int mulBy10000(unsigned int *w, int n) {
    unsigned int carry = 0;
    for (int i = 0; i < n; i++) {
        unsigned long t = (unsigned long)w[i] * 10000u + carry;
        w[i] = (unsigned int)t;
        carry = (unsigned int)(t >> 16);
    }
    return carry;
}


// Round x to `keep` digits, half to even.  `more` says that the value goes
// on after the digits that are there.
static void roundDecimal(Decimal *x, int keep, int more) {
    if (keep < 0) {
        x->n = 0;
        return;
    }
    if (keep >= x->n) return;
    char *d = x->d;
    int up = d[keep] > '5';
    if (d[keep] == '5') {
        for (int i = keep + 1; i < x->n && !more; i++) {
            if (d[i] != '0') more = 1;
        }
        up = more || (keep > 0 && (d[keep - 1] & 1));
    }
    x->n = keep;
    if (!up) return;
    while (keep > 0) {
        if (d[--keep] != '9') {
            d[keep]++;
            return;
        }
        d[keep] = '0';
    }
    // 9.99 became 10.0: a 1 and the zeros that follow.
    d[0] = '1';
    x->n = 1;
    x->point++;
}


// The digits of the finite, positive value in *b, rounded: to `prec`
// places after the point, or with `sig` set to `prec` digits in all.
// buf has DEC_DIGITS bytes and w has DEC_WORDS words.
static NOINLINE void toDecimal(const DblBits *b, int sig,
                                                int prec, char *buf,
                                                unsigned int *w, Decimal *x) {
    unsigned int m[4];
    int e = b->exp ? (int)b->exp - 1075 : -1074;    // of the lowest bit
    for (int i = 0; i < 4; i++) m[i] = b->m[i];
    if (b->exp) m[3] |= 0x10;

    x->d = buf;
    x->n = 0;
    x->point = 1;
    if ((m[0] | m[1] | m[2] | m[3]) == 0) return;   // 0

    // Move m up by e mod 16 bits, into five words; the rest of the shift
    // is whole words.
    int up = e & 15;
    int words = (e - up) / 16;
    unsigned int v[5];
    unsigned int carry = 0;
    for (int i = 0; i < 4; i++) {
        unsigned long t = ((unsigned long)m[i] << up) | carry;
        v[i] = (unsigned int)t;
        carry = (unsigned int)(t >> 16);
    }
    v[4] = carry;
    // v[i] is now word words + i of the number; word 0 and up is the
    // integer part.

    // Integer part.
    int n = words + 5 > 0 ? words + 5 : 0;
    for (int i = 0; i < n; i++) w[i] = i < words ? 0 : v[i - words];
    while (n > 0 && w[n - 1] == 0) n--;
    // A word gives at most 5 digits.  Written from the right.
    int end = n * 5 + 3;
    int at = end;
    while (n > 0) {
        at -= 4;
        fourDigits(divBy10000(w, n), buf + at);
        while (n > 0 && w[n - 1] == 0) n--;
    }
    while (at < end && buf[at] == '0') at++;
    x->d = buf + at;
    x->n = end - at;
    x->point = end - at;

    // Fraction.
    n = words < 0 ? -words : 0;
    for (int i = 0; i < n; i++) w[i] = i < 5 ? v[i] : 0;
    int from = 0;                       // the words below are zero by now
    char *put = buf + end;
    for (;;) {
        while (from < n && w[from] == 0) from++;
        if (from == n) break;
        // One digit more than wanted, for the rounding.
        int have = sig ? x->n : x->n - x->point;
        if (have > prec || put + 4 > buf + DEC_DIGITS) break;
        fourDigits(mulBy10000(w + from, n - from), put);
        put += 4;
        x->n += 4;
        // No leading zeros.
        while (x->n > 0 && x->point <= 0 && x->d[0] == '0') {
            x->d++;
            x->n--;
            x->point--;
        }
        if (x->n == 0) {
            x->d = put = buf + end;
            // Nothing within reach of the precision: stop here.
            if (!sig && -x->point > prec) break;
        }
    }
    // A cut-off that is all there is counts as less than half.
    roundDecimal(x, sig ? prec : x->point + prec, from < n);
    if (x->n == 0) x->point = 1;
}


static NOINLINE void emitDouble(double v, int prec, char spec, const Spec *s) {
    DblBits b;
    decodeDouble(v, &b);
    int upper = spec < 'a';
    char style = (char)(spec | 0x20);       // 'e', 'f' or 'g'
    if (emitInfNan(&b, upper, s)) {
        return;
    }
    if (prec < 0) prec = 6;

    unsigned int w[DEC_WORDS];
    char buf[DEC_DIGITS];
    Decimal x;
    if (style == 'g') {
        // prec counts all digits here.  %e if the exponent is below -4 or
        // not less than the precision, else %f; without trailing zeros.
        if (prec == 0) prec = 1;
        toDecimal(&b, 1, prec, buf, w, &x);
        int exp10 = x.point - 1;
        if (exp10 < -4 || exp10 >= prec) {
            style = 'e';
            prec--;
        } else {
            prec -= x.point;
        }
        if (!s->altForm) {
            while (x.n > 0 && x.d[x.n - 1] == '0') x.n--;
            int left = style == 'e' ? x.n - 1 : x.n - x.point;
            if (left < 0) left = 0;
            if (prec > left) prec = left;
        }
    } else {
        toDecimal(&b, style == 'e', style == 'e' ? prec + 1 : prec, buf, w, &x);
    }

    // The exponent, in reverse.
    char ebuf[24];
    int elen = 0;
    int exp10 = 0;
    if (style == 'e') {
        exp10 = x.point - 1;
        x.point = 1;
        elen = u64ToDec((unsigned long long)(exp10 < 0 ? -exp10 : exp10), ebuf);
        if (elen < 2) ebuf[elen++] = '0';
        ebuf[elen++] = exp10 < 0 ? '-' : '+';
        ebuf[elen++] = upper ? 'E' : 'e';
    }

    char sign = b.sign ? '-' : s->signPlus ? '+' : s->signSpace ? ' ' : 0;
    int dot = prec > 0 || s->altForm;
    int len = (sign ? 1 : 0) + (x.point > 0 ? x.point : 1) + dot + prec + elen;
    int fieldPad = s->width > len ? s->width - len : 0;
    if (!s->leftAlign && !s->zeroPad) emitPad(fieldPad, ' ');
    if (sign) emit(sign);
    if (!s->leftAlign && s->zeroPad) emitPad(fieldPad, '0');
    if (x.point <= 0) emit('0');
    for (int i = 0; i < x.point; i++) emit(i < x.n ? x.d[i] : '0');
    if (dot) emit('.');
    for (int i = x.point; prec > 0; i++, prec--) {
        emit(i >= 0 && i < x.n ? x.d[i] : '0');
    }
    emitRev(ebuf, elen);
    if (s->leftAlign) emitPad(fieldPad, ' ');
}
#endif // LLVM816_NO_FLOAT_PRINTF


// Length modifiers — encoded as small ints to keep the dispatch flat.
enum {
    LEN_NONE = 0,
    LEN_HH,         // hh: char-promoted-to-int
    LEN_H,          // h:  short-promoted-to-int
    LEN_L,          // l:  long
    LEN_LL,         // ll: long long
    LEN_J,          // j:  intmax_t (= long long)
    LEN_Z,          // z:  size_t (= unsigned long)
    LEN_T           // t:  ptrdiff_t (= long)
};


// fmt is arg0 (A register); see banner comment for why the order matters.
static int format(const char *fmt, va_list ap) {
    while (*fmt) {
        char c = *fmt++;
        if (c != '%') {
            emit(c);
            continue;
        }
        Spec s;
        s.leftAlign = 0;
        s.signPlus  = 0;
        s.signSpace = 0;
        s.altForm   = 0;
        s.zeroPad   = 0;
        s.width     = 0;
        s.prec      = -1;
        // Flags (any subset, any order).
        for (;;) {
            char f = *fmt;
            if      (f == '-') s.leftAlign = 1;
            else if (f == '+') s.signPlus  = 1;
            else if (f == ' ') s.signSpace = 1;
            else if (f == '#') s.altForm   = 1;
            else if (f == '0') s.zeroPad   = 1;
            else break;
            fmt++;
        }
        // Width: decimal or `*`.
        if (*fmt == '*') {
            int w = va_arg(ap, int);
            if (w < 0) { s.leftAlign = 1; w = -w; }
            s.width = w;
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') {
                s.width = s.width * 10 + (*fmt - '0');
                fmt++;
            }
        }
        // Precision: `.N` or `.*` (presence enables, default 0 if no digits).
        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') {
                s.prec = va_arg(ap, int);
                if (s.prec < 0) s.prec = -1;    // as if there were none
                fmt++;
            } else {
                s.prec = 0;
                while (*fmt >= '0' && *fmt <= '9') {
                    s.prec = s.prec * 10 + (*fmt - '0');
                    fmt++;
                }
            }
        }
        // Length modifier (one of hh / h / l / ll / j / z / t).
        int len = LEN_NONE;
        if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') { fmt++; len = LEN_HH; }
            else len = LEN_H;
        } else if (*fmt == 'l') {
            fmt++;
            if (*fmt == 'l') { fmt++; len = LEN_LL; }
            else len = LEN_L;
        } else if (*fmt == 'j') { fmt++; len = LEN_J; }
        else if (*fmt == 'z')   { fmt++; len = LEN_Z; }
        else if (*fmt == 't')   { fmt++; len = LEN_T; }
        else if (*fmt == 'L')   { fmt++; }      // long double is double
        char spec = *fmt++;
        // Signed integers.
        if (spec == 'd' || spec == 'i') {
            long long v;
            switch (len) {
                case LEN_HH: v = (signed char)va_arg(ap, int);      break;
                case LEN_H:  v = (short)va_arg(ap, int);            break;
                case LEN_L:  v = (long)va_arg(ap, long);            break;
                case LEN_LL:
                case LEN_J:  v = va_arg(ap, long long);             break;
                case LEN_Z:  v = (long)va_arg(ap, unsigned long);   break;
                case LEN_T:  v = va_arg(ap, long);                  break;
                default:     v = va_arg(ap, int);                   break;
            }
            int isNeg = v < 0;
            unsigned long long mag = isNeg ? (0ull - (unsigned long long)v)
                                            : (unsigned long long)v;
            emitNumber(mag, /*isSigned=*/1, isNeg, 10, 0, &s);
        }
        // Unsigned bases: %u %x %X %o.
        else if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o') {
            unsigned long long v;
            switch (len) {
                case LEN_HH: v = (unsigned char)va_arg(ap, unsigned int);  break;
                case LEN_H:  v = (unsigned short)va_arg(ap, unsigned int); break;
                case LEN_L:  v = va_arg(ap, unsigned long);                break;
                case LEN_LL:
                case LEN_J:  v = va_arg(ap, unsigned long long);           break;
                case LEN_Z:  v = va_arg(ap, unsigned long);                break;
                case LEN_T:  v = va_arg(ap, unsigned long);                break;
                default:     v = va_arg(ap, unsigned int);                 break;
            }
            int base  = (spec == 'u') ? 10 : (spec == 'o') ? 8 : 16;
            int upper = (spec == 'X');
            emitNumber(v, /*isSigned=*/0, 0, base, upper, &s);
        }
        else if (spec == 'c') {
            char ch = (char)va_arg(ap, int);
            int fieldPad = s.width > 1 ? s.width - 1 : 0;
            if (!s.leftAlign) emitPad(fieldPad, ' ');
            emit(ch);
            if (s.leftAlign) emitPad(fieldPad, ' ');
        }
        else if (spec == 's') {
            emitStrField(va_arg(ap, const char *), &s);
        }
#ifndef LLVM816_NO_FLOAT_PRINTF
        else if (spec == 'f' || spec == 'F' ||
                 spec == 'g' || spec == 'G' ||
                 spec == 'e' || spec == 'E') {
            emitDouble(va_arg(ap, double), s.prec, spec, &s);
        }
        else if (spec == 'a' || spec == 'A') {
            emitHexFloat(va_arg(ap, double), spec, &s);
        }
#endif
        else if (spec == 'p') {
            // ptr32 — print as "0xBBBBOOOO" (8 hex digits, bank + offset).
            unsigned long pp = (unsigned long)(unsigned long)va_arg(ap, void *);
            emit('0');
            emit('x');
            Spec p = s;
            p.prec  = 8;
            p.width = 0;
            emitNumber(pp, 0, 0, 16, 0, &p);
        }
        else if (spec == 'n') {
            // Store the number of chars emitted so far through the
            // pointer arg.  Length modifier picks the integer width.
            int count = (int)gTotal;
            switch (len) {
                case LEN_HH: *va_arg(ap, signed char *) = (signed char)count; break;
                case LEN_H:  *va_arg(ap, short *)       = (short)count;       break;
                case LEN_L:  *va_arg(ap, long *)        = (long)count;        break;
                case LEN_LL:
                case LEN_J:  *va_arg(ap, long long *)   = (long long)count;   break;
                case LEN_Z:  *va_arg(ap, unsigned long *) = (unsigned long)count; break;
                case LEN_T:  *va_arg(ap, long *)        = (long)count;        break;
                default:     *va_arg(ap, int *)         = count;              break;
            }
        }
        else if (spec == '%') {
            emit('%');
        }
        else {
            // Unknown conversion — echo `%spec` literally.
            emit('%');
            emit(spec);
        }
    }
    if (gCur < gEnd) {
        *gCur = '\0';
    } else if (gEnd > (char *)0) {
        // Truncated, but n > 0: overwrite the last byte with NUL so
        // the result is a valid C string.  snprintf with n=0 sets
        // gEnd = NULL up front so this branch correctly skips —
        // previously it wrote `gEnd[-1]` to `buf[-1]`, clobbering
        // memory before the buffer.
        gEnd[-1] = '\0';
    }
    return (int)gTotal;
}



int snprintf(char *buf, size_t n, const char *fmt, ...) {
    gCur   = buf;
    // n == 0 must NOT touch the buffer (C99 7.19.6.5).  Setting
    // gEnd = NULL here makes both `gCur < gEnd` and `gEnd > 0`
    // false, so no NUL terminator gets written.
    gEnd   = n ? buf + n : (char *)0;
    gTotal = 0;
    va_list ap;
    va_start(ap, fmt);
    int r = format(fmt, ap);
    va_end(ap);
    return r;
}


int sprintf(char *buf, const char *fmt, ...) {
    gCur   = buf;
    // sprintf is unbounded; see SPRINTF_END_SENTINEL above for the
    // reason we don't use buf + 0xFFFE.
    gEnd   = SPRINTF_END_SENTINEL;
    gTotal = 0;
    va_list ap;
    va_start(ap, fmt);
    int r = format(fmt, ap);
    va_end(ap);
    return r;
}


int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    gCur   = buf;
    gEnd   = n ? buf + n : (char *)0;
    gTotal = 0;
    return format(fmt, ap);
}


int vsprintf(char *buf, const char *fmt, va_list ap) {
    gCur   = buf;
    gEnd   = SPRINTF_END_SENTINEL;
    gTotal = 0;
    return format(fmt, ap);
}


// Format to a function, a buffer at a time: no limit on the length.
#define OUT_BUF 256

int __vformatTo(OutFn out, void *ctx, const char *fmt, va_list ap) {
    char buf[OUT_BUF];
    gBase   = buf;
    gCur    = buf;
    gEnd    = buf + OUT_BUF;
    gTotal  = 0;
    gOut    = out;
    gOutCtx = ctx;
    int r = format(fmt, ap);
    gOut = 0;
    if (gCur != buf) out(ctx, buf, (int)(gCur - buf));
    return r;
}
