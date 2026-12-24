// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Minimal math.h subset for the W65816 runtime.
//
// All operations work directly on the IEEE-754 bit representation
// rather than going through long sequences of soft-float libcalls.
// fabs/copysign/floor/ceil/fmod cover the common needs of routine
// numeric code; transcendentals are intentionally out of scope.
//
// Layout assumed:
//   double = sign(1) | exp(11) | frac(52)   stored little-endian
//            (high word at +6, low word at +0)
//   float  = sign(1) | exp(8)  | frac(23)
//
// We type-pun via __builtin_memcpy + uint64_t / uint32_t to stay
// strict-aliasing-clean.

typedef unsigned long      uint32_t;
typedef unsigned long long uint64_t;
typedef long long          int64_t;


static uint64_t dToBits(double v) {
    uint64_t b;
    __builtin_memcpy(&b, &v, sizeof(b));
    return b;
}


static double dFromBits(uint64_t b) {
    double v;
    __builtin_memcpy(&v, &b, sizeof(v));
    return v;
}


static uint32_t fToBits(float v) {
    uint32_t b;
    __builtin_memcpy(&b, &v, sizeof(b));
    return b;
}


static float fFromBits(uint32_t b) {
    float v;
    __builtin_memcpy(&v, &b, sizeof(v));
    return v;
}


#define D_SIGN   0x8000000000000000ULL
#define D_INF    0x7FF0000000000000ULL
#define D_ONE    0x3FF0000000000000ULL
#define D_MANT   0x000FFFFFFFFFFFFFULL  // the stored mantissa bits
#define D_LEAD   0x0010000000000000ULL  // the implicit leading 1
#define D_HUGE2  0x7FE0000000000000ULL  // 2^1023: doubling it overflows
#define D_TINY2  0x0020000000000000ULL  // 2^-1021: halving it loses a bit
#define D_BIAS   1023
#define D_EMAX   1023                   // the largest finite exponent
#define D_EMIN   (-1022)                // the smallest normal exponent
#define D_MBITS  52                     // stored mantissa bits
#define F_SIGN   0x80000000UL
#define F_MANT   0x007FFFFFUL
#define F_EXP    0xFFu                  // a float's biased exponent field
#define F_BIAS   127
#define F_MBITS  23

// fpclassify's answers.  MUST stay in lock-step with math.h, which this
// file cannot include (the smoke test builds it without the runtime's
// include path, where <math.h> would be the host's).
#define FP_NAN       0
#define FP_INFINITE  1
#define FP_NORMAL    2
#define FP_SUBNORMAL 3
#define FP_ZERO      4


// Used before their definitions (this file does not include math.h).
double exp(double x);
double log(double x);
double ldexp(double x, int n);
double rint(double x);


// clang's library-call simplifier rewrites (float)floor((double)x) into
// floorf(x), which is exact for the rounding and min/max functions; inside
// floorf itself that is a call to itself, so every floorf, ceilf, truncf,
// roundf, fmaxf and fminf recursed until the stack overran the program.
// no_builtin("f") stops the rewrite inside the one wrapper that needs it.
#define NO_SHRINK(f) __attribute__((no_builtin(#f)))


// Special-value paths kept out of line: inlined, they grew the ordinary
// path's frame and register traffic by several percent.
#define COLD __attribute__((noinline))


// The top word of a double's bits: sign, exponent and the mantissa's top
// four bits.  Free to extract, so exponent tests go through it instead of
// 64-bit compares.
static unsigned topWord(uint64_t b) {
    return (unsigned)(b >> 48);
}


// 1 when the double with bits b is an infinity or a NaN.  The top word
// holds the whole exponent, so this is one masked compare.
static int isNonFinite(uint64_t b) {
    return (topWord(b) & 0x7FF0u) == 0x7FF0u;
}


// 1 when the double with bits b is a NaN (its magnitude is above
// infinity's).  A 64-bit compare, so callers screen with isNonFinite.
static int isNanBits(uint64_t b) {
    return (b & ~D_SIGN) > D_INF;
}


// 1 when the double with bits b is +0 or -0.  Spelled word by word: the
// optimizer turns a 64-bit `(b & ~sign) == 0` back into `x == 0.0`, which
// on this target is a soft-float libcall compare (~500 cycles).
static int isZeroBits(uint64_t b) {
    return (((unsigned)(b >> 48) & 0x7FFFu) | (unsigned)(b >> 32) |
            (unsigned)(b >> 16) | (unsigned)b) == 0u;
}


// The mantissa of the finite, nonzero magnitude a with its leading 1 at
// bit 52, and its unbiased exponent: a subnormal is shifted up until it
// has one.
static uint64_t dUnpack(uint64_t a, int *eOut) {
    int      e = (int)(a >> D_MBITS);
    uint64_t m = a & D_MANT;
    if (e == 0) {
        e = 1;
        while ((m & D_LEAD) == 0) {
            m <<= 1;
            e--;
        }
    } else {
        m |= D_LEAD;
    }
    *eOut = e - D_BIAS;
    return m;
}


// sign | m * 2^(e - 52), m's leading 1 at bit 52.  Past the largest
// exponent it is an infinity; below the smallest normal one it is rounded
// to nearest, ties to even, into a subnormal or zero (a carry into bit 52
// lands on the smallest normal, as it should).  e is a long so that huge
// ldexp scales cannot wrap a 16-bit int.
static double dBuild(uint64_t sign, uint64_t m, long e) {
    unsigned shift;
    uint64_t q;
    uint64_t rest;
    uint64_t half;
    if (e > D_EMAX) {
        return dFromBits(sign | D_INF);
    }
    if (e >= D_EMIN) {
        return dFromBits(sign | ((uint64_t)(e + D_BIAS) << D_MBITS) | (m & D_MANT));
    }
    if (e < D_EMIN - D_MBITS - 1) {
        return dFromBits(sign);         // under half the smallest subnormal
    }
    shift = (unsigned)(D_EMIN - e);
    q     = m >> shift;
    rest  = m & (((uint64_t)1 << shift) - 1);
    half  = (uint64_t)1 << (shift - 1);
    if (rest > half || (rest == half && (q & 1))) {
        q++;
    }
    return dFromBits(sign | q);
}


// sqrt and log of an infinity or a NaN: +inf maps to itself, a NaN to
// itself quieted (x + x does both), -inf is a domain error like any other
// negative argument.  Without this the series below turned +inf into a
// finite value and a NaN into a plausible-looking number.
static double nonFiniteArg(double x, uint64_t b) {
    if (b == 0xFFF0000000000000ULL) {
        return __builtin_nan("");
    }
    return x + x;
}


double fabs(double x) {
    return dFromBits(dToBits(x) & ~((uint64_t)1 << 63));
}


float fabsf(float x) {
    return fFromBits(fToBits(x) & ~((uint32_t)1 << 31));
}


double copysign(double x, double y) {
    uint64_t mask = (uint64_t)1 << 63;
    return dFromBits((dToBits(x) & ~mask) | (dToBits(y) & mask));
}


float copysignf(float x, float y) {
    uint32_t mask = (uint32_t)1 << 31;
    return fFromBits((fToBits(x) & ~mask) | (fToBits(y) & mask));
}


// floor(x) = round toward -inf.  Truncate the fraction bits below
// the integer position; if any non-zero bit was discarded for a
// negative value, subtract one (round more negative).
double floor(double x) {
    uint64_t b = dToBits(x);
    int      e = (int)((b >> 52) & 0x7FF) - 1023;
    if (e < 0) {
        // |x| < 1: floor(positive) = 0, floor(negative) = -1, and a zero
        // keeps its sign.  -1 for -0 made ceil(+0), which is -floor(-0),
        // come out as 1.
        if (isZeroBits(b)) {
            return x;
        }
        return (b >> 63) ? -1.0 : 0.0;
    }
    if (e >= 52) {
        return x;  // already integer (or NaN/Inf)
    }
    uint64_t fracMask = ((uint64_t)1 << (52 - e)) - 1;
    if ((b & fracMask) == 0) {
        return x;  // already integer
    }
    uint64_t truncBits = b & ~fracMask;
    double   truncVal  = dFromBits(truncBits);
    // For negatives with a non-zero discarded fraction, subtract 1.
    if (b >> 63) {
        truncVal = truncVal - 1.0;
    }
    return truncVal;
}


double ceil(double x) {
    return -floor(-x);
}


NO_SHRINK(floor) float floorf(float x) {
    return (float)floor((double)x);
}


NO_SHRINK(ceil) float ceilf(float x) {
    return (float)ceil((double)x);
}


// fmod's special cases follow C99 Annex F: a NaN operand, an infinite x or
// a zero y give NaN; an infinite y gives x back.  They are screened on the
// bits, which also replaced a `y == 0.0` libcall compare.
static COLD double fmodSpecial(double x, double y) {
    uint64_t xb = dToBits(x);
    uint64_t yb = dToBits(y);
    if (isNanBits(xb) || isNanBits(yb)) {
        return x + y;                       // the NaN, quieted
    }
    if (isNonFinite(xb) || isZeroBits(yb)) {
        return __builtin_nan("");           // domain error
    }
    return x;                               // infinite y
}


// fmod(x, y) is always exactly representable, so it is computed exactly:
// long division of the mantissas, one quotient bit a step, keeping only
// the remainder (as musl and fdlibm do).  It takes x's sign, a zero one
// included.  x - trunc(x / y) * y, used before, was off by whole multiples
// of y once x / y rounded (fmod(1e20, 0.1), fmod(-1e300, 7)).  The loop
// runs once per bit of exponent difference, so fmod(DBL_MAX, 1e-300) is
// slow but exact.
double fmod(double x, double y) {
    uint64_t xb = dToBits(x);
    uint64_t yb = dToBits(y);
    uint64_t sign;
    uint64_t xa;
    uint64_t ya;
    uint64_t mx;
    uint64_t my;
    int      ex;
    int      ey;
    if (isNonFinite(xb) || isNonFinite(yb) || isZeroBits(yb)) {
        return fmodSpecial(x, y);
    }
    sign = xb & D_SIGN;
    xa   = xb & ~D_SIGN;
    ya   = yb & ~D_SIGN;
    if (xa <= ya) {
        // |x| < |y| is its own remainder (a zero x too); |x| == |y| leaves 0.
        return (xa == ya) ? dFromBits(sign) : x;
    }
    mx = dUnpack(xa, &ex);
    my = dUnpack(ya, &ey);
    for (; ex > ey; ex--) {
        if (mx >= my) {
            mx -= my;
            if (mx == 0) {
                return dFromBits(sign);
            }
        }
        mx <<= 1;
    }
    if (mx >= my) {
        mx -= my;
        if (mx == 0) {
            return dFromBits(sign);
        }
    }
    while ((mx & D_LEAD) == 0) {
        mx <<= 1;
        ex--;
    }
    return dBuild(sign, mx, ex);
}


float fmodf(float x, float y) {
    return (float)fmod((double)x, (double)y);
}


// sqrt, one result bit at a time in integers: exact, rounded to nearest, and
// cheaper than Newton's method, which needs a division per step.
//
// The sign and zero tests read the IEEE-754 bits directly: cheaper than
// a `<` / `>=` libcall compare.
double sqrt(double x) {
    uint64_t b;
    __builtin_memcpy(&b, &x, sizeof(b));
    // Check zero first (positive or negative) — IEEE-754 says
    // sqrt(+0)=+0 and sqrt(-0)=-0; both lower 63 bits are zero.
    if ((b & ~((uint64_t)1 << 63)) == 0) {
        return x;
    }
    if (isNonFinite(b)) {
        return nonFiniteArg(x, b);
    }
    if (b & ((uint64_t)1 << 63)) {
        return 0.0 / 0.0;  // NaN for negatives
    }
    int e = (int)((topWord(b) & 0x7FF0u) >> 4);
    uint64_t m = b & D_MANT;
    if (e != 0) {
        m |= D_LEAD;
    } else {
        e = 1;
        while ((m & D_LEAD) == 0) {
            m <<= 1;
            e--;
        }
    }
    // x = m * 2^(e - 1075), and the exponent left over has to be even.
    e -= 1023;
    if (e & 1) {
        m <<= 1;
        e--;
    }
    m <<= 1;
    // q gets 53 bits and one more to round by; s is 2q, m what is left.
    uint64_t q = 0;
    uint64_t s = 0;
    for (uint64_t r = (uint64_t)1 << 53; r != 0; r >>= 1) {
        uint64_t t = s + r;
        if (t <= m) {
            s = t + r;
            m -= t;
            q += r;
        }
        m <<= 1;
    }
    // Never a tie: a root with 54 bits has a square with more than 53.
    q = (q + 1) >> 1;
    b = q + ((uint64_t)(unsigned int)(e / 2 + 1022) << 52);
    __builtin_memcpy(&x, &b, sizeof(x));
    return x;
}


float sqrtf(float x) {
    return (float)sqrt((double)x);
}


// 0 when the finite, nonzero y is not an integer, 1 when it is an odd one
// and 2 when it is an even one.  e is y's unbiased exponent; only pow's
// rare paths need this, the |y| < 2^15 integer path tests (int)y instead.
static int intClass(double y, int e) {
    if (e < 0) {
        return 0;                       // 0 < |y| < 1
    }
    if (e >= 53) {
        return 2;                       // every double from 2^53 up is even
    }
    if (dToBits(floor(y)) != dToBits(y)) {
        return 0;
    }
    double h = y * 0.5;
    return (dToBits(floor(h)) == dToBits(h)) ? 2 : 1;
}


// The high word's mantissa bits below the unit of a double whose unbiased
// exponent is 0..14: nonzero ones make it a non-integer.
static const uint32_t kPowFracHi[15] = {
    0xFFFFFUL, 0x7FFFFUL, 0x3FFFFUL, 0x1FFFFUL, 0xFFFFUL, 0x7FFFUL, 0x3FFFUL,
    0x1FFFUL, 0xFFFUL, 0x7FFUL, 0x3FFUL, 0x1FFUL, 0xFFUL, 0x7FUL, 0x3FUL
};


// pow when x is a zero or an infinity or either operand is a NaN or y is
// an infinity (y is not a zero, x is not +1).  C99 F.9.4.4: a NaN operand
// gives NaN; pow(-1, +-inf) is 1, otherwise an infinite y gives +inf when
// |x| > 1 agrees with y > 0 and +0 when not; a zero or infinite x gives
// +inf or +0 by y's sign (inverted for a zero x), negated for a negative x
// raised to an odd integer.
static COLD double powSpecial(double x, double y, uint64_t xb, uint64_t yb) {
    if (isNanBits(xb) || isNanBits(yb)) {
        return x + y;                   // the NaN, quieted
    }
    uint64_t xa = xb & ~D_SIGN;
    int yNeg = (int)(yb >> 63);
    if ((yb & ~D_SIGN) == D_INF) {
        if (xa == D_ONE) {
            return 1.0;                 // pow(-1, +-inf)
        }
        return ((xa > D_ONE) != yNeg) ? __builtin_inf() : 0.0;
    }
    int e = (int)((topWord(yb) >> 4) & 0x7FFu) - 1023;
    int huge = isZeroBits(xb) ? yNeg : !yNeg;
    double r = huge ? __builtin_inf() : 0.0;
    return ((xb >> 63) && intClass(y, e) == 1) ? -r : r;
}


// x raised to the integer n (1 / x^n when neg) by repeated squaring,
// exact whenever the result is representable.
static double powInt(double x, unsigned int n, int neg) {
    const unsigned int n0 = n;
    double r = 1.0;
    double base = x;
    while (n > 0) {
        if (n & 1) {
            r = r * base;
        }
        base = base * base;
        n = n >> 1;
    }
    if (neg) {
        // x^n may overflow although 1 / x^n is a subnormal.
        r = isNonFinite(dToBits(r)) ? powInt(1.0 / x, n0, 0) : 1.0 / r;
    }
    return r;
}


// pow(x, y).  C99 F.9.4.4's special cases first: pow(x, +-0) and pow(+1, y)
// are 1 even when the other operand is a NaN; zeros, infinities and NaNs go
// to powSpecial.  An integer y below 2^15 in magnitude is repeated
// multiplication (exact whenever the result is representable); any other y
// is exp(y * log|x|), as accurate as those (~1e-6), and a negative x
// raised to a non-integer is a domain error.  Every non-integer y except
// 0.5 used to return 0.
double pow(double x, double y) {
    uint64_t xb = dToBits(x);
    uint64_t yb = dToBits(y);
    if (isZeroBits(yb) || xb == D_ONE) {
        return 1.0;
    }
    if (isNonFinite(xb) || isNonFinite(yb) || isZeroBits(xb)) {
        return powSpecial(x, y, xb, yb);
    }
    int e = (int)((topWord(yb) >> 4) & 0x7FFu) - 1023;
    int xNeg = (int)(xb >> 63);
    if (e < 15) {
        // 1 <= |y| < 2^15: y is an integer when every mantissa bit below
        // its unit is clear.  From the bits: (int)y and back through
        // __fixdfsi / __floatsidf normalize bit by bit and cost more than
        // the multiplications of pow(2, 10).  The high word's bit 20 is the
        // implicit leading 1; bits 5..20 of it, as 16 bits, hold every bit
        // of an integer below 2^15.
        uint32_t hi = (uint32_t)(yb >> 32);
        if (e >= 0 && (uint32_t)yb == 0 && (hi & kPowFracHi[e]) == 0) {
            unsigned int n = (((unsigned int)(hi >> 5) & 0x7FFFu) | 0x8000u) >> (15 - e);
            return powInt(x, n, (int)(yb >> 63));
        }
        if (xNeg) {
            return __builtin_nan("");   // negative x, non-integer y
        }
        if (yb == 0x3FE0000000000000ULL) {
            return sqrt(x);             // y == 0.5
        }
        return exp(y * log(x));
    }
    int yc = intClass(y, e);
    if (xNeg && yc == 0) {
        return __builtin_nan("");
    }
    double r = exp(y * log(fabs(x)));
    return (xNeg && yc == 1) ? -r : r;
}


float powf(float x, float y) {
    return (float)pow((double)x, (double)y);
}


// ----- transcendentals --------------------------------------------------
// All implemented via range-reduction + Taylor series.  Accuracy is in
// the ~1e-6 range — good enough for typical IIgs-era numeric work,
// well short of glibc-quality.  The soft-double libcalls dominate the
// cost; each transcendental is dozens of milliseconds to seconds in
// MAME, so don't put these in tight inner loops.

#define M_PI       3.14159265358979323846
#define M_2PI      6.28318530717958647692
#define M_HALF_PI  1.57079632679489661923
#define M_QUART_PI 0.78539816339744830962
#define M_3QUAR_PI 2.35619449019234492885
#define M_LN2      0.69314718055994530942


// sin via Taylor: x - x^3/6 + x^5/120 - x^7/5040 + x^9/362880 - x^11/39916800
// Range-reduce first by subtracting multiples of 2*pi, then fold into
// [-pi/2, pi/2] using sin(pi - x) = sin(x), sin(-x) = -sin(x).
double sin(double x) {
    // Reduce to [-pi, pi].
    double k = floor((x + M_PI) / M_2PI);
    x = x - k * M_2PI;
    // Fold to [-pi/2, pi/2] via sign-bit-test (avoids __ltdf2).
    uint64_t b;
    __builtin_memcpy(&b, &x, sizeof(b));
    int sign = (int)(b >> 63) & 1;
    if (sign) {
        // x < 0: work with -x and negate result at end.
        b ^= ((uint64_t)1 << 63);
        __builtin_memcpy(&x, &b, sizeof(x));
    }
    if (x > M_HALF_PI) {
        x = M_PI - x;  // reflect about pi/2
    }
    double x2 = x * x;
    double term = x;
    double s = term;
    term = term * x2; s = s - term * (1.0 / 6.0);
    term = term * x2; s = s + term * (1.0 / 120.0);
    term = term * x2; s = s - term * (1.0 / 5040.0);
    term = term * x2; s = s + term * (1.0 / 362880.0);
    term = term * x2; s = s - term * (1.0 / 39916800.0);
    if (sign) {
        s = -s;
    }
    return s;
}


double cos(double x) {
    return sin(x + M_HALF_PI);
}


// tan(x) = sin(x) / cos(x).  No special handling for poles at pi/2
// + n*pi (where cos(x) == 0): the soft-double divide returns +/-Inf,
// which is the IEEE-754-correct answer.  Accuracy follows sin/cos
// (~1e-6) but degrades fast as |x| approaches a pole.
double tan(double x) {
    return sin(x) / cos(x);
}


float sinf(float x) {
    return (float)sin((double)x);
}


float cosf(float x) {
    return (float)cos((double)x);
}


float tanf(float x) {
    return (float)tan((double)x);
}


// exp via 2^k * e^r where x = k*ln2 + r, |r| < ln2/2.  Then Taylor
// series for e^r converges in ~10 terms.  k * 2 multiplication uses
// the IEEE-754 layout (add k to exponent field).
// 1/n for the Taylor terms: a table of the correctly rounded constants,
// which the run-time 1.0 / n computed identically at ~60000 cycles each.
static const double kInvN[13] = {
    0.0, 1.0, 1.0 / 2.0, 1.0 / 3.0, 1.0 / 4.0, 1.0 / 5.0, 1.0 / 6.0,
    1.0 / 7.0, 1.0 / 8.0, 1.0 / 9.0, 1.0 / 10.0, 1.0 / 11.0, 1.0 / 12.0
};


double exp(double x) {
    uint64_t xb = dToBits(x);
    // |x| >= 1024, the infinities and the NaNs: the result is surely past
    // the double range (and k below would not fit an int), so exp(+inf)
    // and every large x overflow to +inf and exp(-inf) and every large
    // negative x underflow to +0.  A NaN comes back quieted.
    if ((topWord(xb) & 0x7FF0u) >= 0x4090u) {
        if (isNanBits(xb)) {
            return x + x;
        }
        return (xb >> 63) ? 0.0 : __builtin_inf();
    }
    // k = round(x / ln2); multiplying by 1/ln2 instead of dividing saves a
    // soft division, and any k within one of the exact one still leaves r
    // well inside the series' fast-converging range.
    double k_d = floor(x * 1.44269504088896340736 + 0.5);
    double r   = x - k_d * M_LN2;
    int    k   = (int)k_d;
    // Taylor: 1 + r + r^2/2 + r^3/6 + ... + r^12/479001600
    double term = 1.0;
    double s    = 1.0;
    for (int n = 1; n <= 12; n++) {
        term = term * r * kInvN[n];
        s    = s + term;
    }
    // Multiply by 2^k by adding k to the IEEE-754 exponent field.
    uint64_t b;
    __builtin_memcpy(&b, &s, sizeof(b));
    uint64_t e = (b >> 52) & 0x7FF;
    int      en = (int)e + k;
    if (en >= 0x7FF) {
        return 1.0 / 0.0;  // overflow -> inf
    }
    if (en <= 0) {
        return dBuild(0, (b & D_MANT) | D_LEAD, (long)en - D_BIAS);
    }
    b = (b & ~((uint64_t)0x7FF << 52)) | ((uint64_t)en << 52);
    __builtin_memcpy(&s, &b, sizeof(s));
    return s;
}


float expf(float x) {
    return (float)exp((double)x);
}


// 1/(2n+1) for the log and atan series: a table of the correctly rounded
// constants (the run-time division gave the same values at ~60000 cycles
// each).
#define LOG_TERMS    8
#define ATAN_TERMS   18                 // ~1e-15 at tan(pi/8)
static const double kInvOdd[ATAN_TERMS + 1] = {
    1.0, 1.0 / 3.0, 1.0 / 5.0, 1.0 / 7.0, 1.0 / 9.0, 1.0 / 11.0, 1.0 / 13.0,
    1.0 / 15.0, 1.0 / 17.0, 1.0 / 19.0, 1.0 / 21.0, 1.0 / 23.0, 1.0 / 25.0,
    1.0 / 27.0, 1.0 / 29.0, 1.0 / 31.0, 1.0 / 33.0, 1.0 / 35.0, 1.0 / 37.0
};


// log: x = 2^k * m where m in [1, 2).  log(x) = k*ln2 + log(m).
// log(m) for m in [1,2) computed via the substitution u = (m-1)/(m+1)
// giving log(m) = 2 * (u + u^3/3 + u^5/5 + ...) — converges fast for
// m in [1,2).
double log(double x) {
    uint64_t b;
    __builtin_memcpy(&b, &x, sizeof(b));
    // log(±0) = -Infinity (pole error).  Mask off the sign bit when
    // testing for zero so -0.0 lands here instead of the negative path.
    if ((b & ~((uint64_t)1 << 63)) == 0) {
        return -1.0 / 0.0;
    }
    if (isNonFinite(b)) {
        return nonFiniteArg(x, b);
    }
    if (b & ((uint64_t)1 << 63)) {
        return 0.0 / 0.0;  // log(negative) = NaN (domain error)
    }
    int e;
    // With the exponent field at 1023, m lands in [1, 2).
    b = (dUnpack(b, &e) & D_MANT) | D_ONE;
    double m;
    __builtin_memcpy(&m, &b, sizeof(m));
    double u  = (m - 1.0) / (m + 1.0);
    double u2 = u * u;
    double term = u;
    double s    = term;
    for (int n = 1; n <= LOG_TERMS; n++) {
        term = term * u2;
        s    = s + term * kInvOdd[n];
    }
    return 2.0 * s + (double)e * M_LN2;
}


float logf(float x) {
    return (float)log((double)x);
}


// atan: |x| >= 1 goes through atan(x) = pi/2 - atan(1/x), and from
// tan(pi/8) on, atan(t) = pi/4 + atan((t - 1) / (t + 1)), which leaves
// |t| <= tan(pi/8) ~ 0.414 for the series t - t^3/3 + t^5/5 - ..., whose
// terms then shrink 0.17x apiece.  Without the pi/4 step (which the old
// comment promised but the code never did) the series ran at |t| up to 1,
// where 25 terms are only ~1% accurate: atan(1) was 0.795, not 0.785.
#define ATAN_SHIFT_TOP 0x3FDAu          // top word of 0.40625, just under tan(pi/8)
double atan(double x) {
    uint64_t b      = dToBits(x);
    int      sign   = (int)(b >> 63) & 1;
    int      invert = 0;
    int      shift  = 0;
    double   x2;
    double   term;
    double   s;
    if (isNanBits(b)) {
        return x + x;
    }
    if (sign) {
        b ^= D_SIGN;
        x = dFromBits(b);
    }
    // |x| >= 1 from the bits: the exponent is 1023 or more.
    if (((topWord(b) >> 4) & 0x7FFu) >= (unsigned)D_BIAS) {
        x = 1.0 / x;
        invert = 1;
    }
    if (topWord(dToBits(x)) >= ATAN_SHIFT_TOP) {
        x = (x - 1.0) / (x + 1.0);
        shift = 1;
    }
    x2   = x * x;
    term = x;
    s    = term;
    for (int n = 1; n <= ATAN_TERMS; n++) {
        term = term * x2;
        if (n & 1) {
            s = s - term * kInvOdd[n];
        } else {
            s = s + term * kInvOdd[n];
        }
    }
    if (shift) {
        s = M_QUART_PI + s;
    }
    if (invert) {
        s = M_HALF_PI - s;
    }
    if (sign) {
        s = -s;
    }
    return s;
}


float atanf(float x) {
    return (float)atan((double)x);
}


// atan2 with a zero, an infinity or a NaN, per C99 F.9.1.4: a NaN operand
// gives NaN; otherwise the result takes y's sign and its magnitude is
//   y = inf:   pi/4 (x = +inf), 3pi/4 (x = -inf), pi/2 (x finite);
//   x = inf:   0 (x = +inf) or pi (x = -inf) for a finite y;
//   y = 0:     0 for x > 0 or x = +0, pi for x < 0 or x = -0;
//   x = 0:     pi/2 for a finite, nonzero y.
// Every x = +-0 case used to give +-pi/2 (atan2(0, 0) too), and the
// infinite pairs went through inf / inf to NaN.
static COLD double atan2Special(double y, double x, uint64_t yb, uint64_t xb) {
    uint64_t ya   = yb & ~D_SIGN;
    uint64_t xa   = xb & ~D_SIGN;
    int      xNeg = (int)(xb >> 63);
    double   r;
    if (isNanBits(xb) || isNanBits(yb)) {
        return x + y;
    }
    if (ya == D_INF) {
        r = (xa == D_INF) ? (xNeg ? M_3QUAR_PI : M_QUART_PI) : M_HALF_PI;
    } else if (xa == D_INF || ya == 0) {
        r = xNeg ? M_PI : 0.0;
    } else {
        r = M_HALF_PI;
    }
    return (yb >> 63) ? -r : r;
}


// atan2: atan(y / x) moved to x's half-plane.  A y / x that overflows or
// underflows still lands right (atan(+-inf) is +-pi/2, atan(+-0) +-0).
double atan2(double y, double x) {
    uint64_t xb = dToBits(x);
    uint64_t yb = dToBits(y);
    double   a;
    if (isNonFinite(xb) || isNonFinite(yb) || isZeroBits(xb) || isZeroBits(yb)) {
        return atan2Special(y, x, yb, xb);
    }
    a = atan(y / x);
    if ((xb >> 63) == 0) {
        return a;
    }
    return (yb >> 63) ? a - M_PI : a + M_PI;
}


float atan2f(float y, float x) {
    return (float)atan2((double)y, (double)x);
}


// asin: asin(x) = atan(x / sqrt(1 - x*x))
double asin(double x) {
    double r = 1.0 - x * x;
    if (r <= 0.0) {
        // |x| > 1 is a domain error; |x| == 1 is exactly +-pi/2.
        if (r < 0.0) {
            return __builtin_nan("");
        }
        uint64_t b;
        __builtin_memcpy(&b, &x, sizeof(b));
        return (b >> 63) ? -M_HALF_PI : M_HALF_PI;
    }
    return atan(x / sqrt(r));
}


float asinf(float x) {
    return (float)asin((double)x);
}


double acos(double x) {
    return M_HALF_PI - asin(x);
}


float acosf(float x) {
    return (float)acos((double)x);
}


// sinh(+-0) is +-0 (the formula gives +0 for both); infinities and NaNs
// come through exp: sinh(+-inf) = +-inf.
double sinh(double x) {
    if (isZeroBits(dToBits(x))) {
        return x;
    }
    double e = exp(x);
    return (e - 1.0 / e) * 0.5;
}


float sinhf(float x) {
    return (float)sinh((double)x);
}


double cosh(double x) {
    double e = exp(x);
    return (e + 1.0 / e) * 0.5;
}


float coshf(float x) {
    return (float)cosh((double)x);
}


// tanh is +-1 to double precision from |x| = 22 on; from 32 (a top-word
// test) the formula would reach inf / inf = NaN once exp(2x) overflows, so
// return +-1 there, which also covers tanh(+-inf).  tanh(+-0) is +-0.
double tanh(double x) {
    uint64_t b = dToBits(x);
    if ((topWord(b) & 0x7FF0u) >= 0x4040u) {
        if (isNanBits(b)) {
            return x + x;
        }
        return (b >> 63) ? -1.0 : 1.0;
    }
    if (isZeroBits(b)) {
        return x;
    }
    double e2 = exp(x + x);
    return (e2 - 1.0) / (e2 + 1.0);
}


float tanhf(float x) {
    return (float)tanh((double)x);
}


// ---- Classification ------------------------------------------------
//
// Implemented as functions rather than the C99 macros so they can be
// referenced from outside math.h. The math.h header also exposes them
// as macros that expand to these calls.

int __isnan_d(double x) {
    uint64_t b = dToBits(x);
    return ((b >> 52) & 0x7FF) == 0x7FF && (b & 0xFFFFFFFFFFFFFULL) != 0;
}


int __isinf_d(double x) {
    uint64_t b = dToBits(x);
    return ((b >> 52) & 0x7FF) == 0x7FF && (b & 0xFFFFFFFFFFFFFULL) == 0;
}


int __isfinite_d(double x) {
    return ((dToBits(x) >> 52) & 0x7FF) != 0x7FF;
}


int __signbit_d(double x) {
    return (int)(dToBits(x) >> 63);
}


// ---- Rounding ------------------------------------------------------

// trunc: round toward zero. = floor for positive, ceil for negative.
double trunc(double x) {
    return (dToBits(x) >> 63) ? ceil(x) : floor(x);
}


NO_SHRINK(trunc) float truncf(float x) {
    return (float)trunc((double)x);
}


// round: round half away from zero.  floor(|x| + 0.5) is exact only in
// between: below 0.5 the addition can round up to 1 (0.49999999999999994
// rounded to 1), and from 2^52 on, where every double is an integer, it
// can round an odd x up to the next even one.
double round(double x) {
    uint64_t b = dToBits(x);
    unsigned e = (topWord(b) >> 4) & 0x7FFu;
    if (e < 1022u) {
        return (b >> 63) ? -0.0 : 0.0;  // |x| < 0.5, zeros keep their sign
    }
    if (e >= 1075u) {
        return x + 0.0;                 // integer, infinity or NaN (quieted)
    }
    return (b >> 63) ? -floor(-x + 0.5) : floor(x + 0.5);
}


NO_SHRINK(round) float roundf(float x) {
    return (float)round((double)x);
}


// ---- Min / max / positive difference -------------------------------

double fmax(double x, double y) {
    if (__isnan_d(x)) return y;
    if (__isnan_d(y)) return x;
    return x > y ? x : y;
}


double fmin(double x, double y) {
    if (__isnan_d(x)) return y;
    if (__isnan_d(y)) return x;
    return x < y ? x : y;
}


double fdim(double x, double y) {
    if (x > y) {
        return x - y;
    }
    // Unordered compares false too: a NaN operand gives NaN, not +0.
    if (isNanBits(dToBits(x)) || isNanBits(dToBits(y))) {
        return x + y;
    }
    return 0.0;
}


NO_SHRINK(fmax) float fmaxf(float x, float y) { return (float)fmax((double)x, (double)y); }
NO_SHRINK(fmin) float fminf(float x, float y) { return (float)fmin((double)x, (double)y); }
float fdimf(float x, float y) { return (float)fdim((double)x, (double)y); }


// ---- FP decomposition ----------------------------------------------

// ldexp(x, n) = x * 2^n on the bits: exact unless the result leaves the
// double range, where it is +-inf or a correctly rounded subnormal / zero.
// It used to multiply a zero or subnormal x by 2 n times (ldexp(0, 30000)
// ran 30000 soft multiplies), and its 16-bit exponent sum wrapped: ldexp(1, 32767)
// was 0, not inf.
double ldexp(double x, int n) {
    uint64_t b = dToBits(x);
    uint64_t m;
    int      e;
    if (isNonFinite(b) || isZeroBits(b)) {
        return x;
    }
    m = dUnpack(b & ~D_SIGN, &e);
    return dBuild(b & D_SIGN, m, (long)e + n);
}


float ldexpf(float x, int n) {
    return (float)ldexp((double)x, n);
}


// frexp(x, *e): split x into normalized fraction in [0.5, 1) (or 0)
// and integer exponent. x = frac * 2^e.
// A subnormal x is normalized first (it used to come back unchanged with
// *eOut = 0); zeros, infinities and NaNs come back as they are, *eOut 0.
double frexp(double x, int *eOut) {
    uint64_t b = dToBits(x);
    uint64_t m;
    int      e;
    if (isNonFinite(b) || isZeroBits(b)) {
        *eOut = 0;
        return x;
    }
    m     = dUnpack(b & ~D_SIGN, &e);
    *eOut = e + 1;
    return dFromBits((b & D_SIGN) | ((uint64_t)(D_BIAS - 1) << D_MBITS) | (m & D_MANT));
}


float frexpf(float x, int *eOut) {
    double r = frexp((double)x, eOut);
    return (float)r;
}


// modf(x, *iptr): split into integer and fractional parts, both with
// the same sign as x, on the bits.  x - trunc(x) made modf(+-inf) a NaN
// (inf - inf) and gave a +0 fraction for -2.0 and -0.0.  C99 F.9.3.12:
// modf(+-inf) is +-0 with *iptr = +-inf; a NaN is both parts.
double modf(double x, double *iptr) {
    uint64_t b    = dToBits(x);
    uint64_t sign = b & D_SIGN;
    int      e    = (int)((topWord(b) >> 4) & 0x7FFu) - D_BIAS;
    uint64_t frac;
    if (e >= D_MBITS) {
        *iptr = x;                      // integral, infinite or NaN
        return isNanBits(b) ? x : dFromBits(sign);
    }
    if (e < 0) {
        *iptr = dFromBits(sign);        // |x| < 1, subnormals included
        return x;
    }
    frac = D_MANT >> e;                 // the bits below the unit
    if ((b & frac) == 0) {
        *iptr = x;
        return dFromBits(sign);
    }
    *iptr = dFromBits(b & ~frac);
    return x - *iptr;                   // exact
}


// modff on the float's own bits.
float modff(float x, float *iptr) {
    uint32_t b    = fToBits(x);
    uint32_t sign = b & F_SIGN;
    int      e    = (int)((b >> F_MBITS) & F_EXP) - F_BIAS;
    uint32_t frac;
    if (e >= F_MBITS) {
        *iptr = x;
        return ((b & ~F_SIGN) > ((uint32_t)F_EXP << F_MBITS)) ? x : fFromBits(sign);
    }
    if (e < 0) {
        *iptr = fFromBits(sign);
        return x;
    }
    frac = F_MANT >> e;
    if ((b & frac) == 0) {
        *iptr = x;
        return fFromBits(sign);
    }
    *iptr = fFromBits(b & ~frac);
    return x - *iptr;
}


// ---- log10 / log2 / exp2 -------------------------------------------
//
// All routed through log() / exp() with the conversion constant.

double log10(double x) {
    // 1 / ln(10) = 0.43429448190325182765112891891660508229439700580366
    return log(x) * 0.43429448190325182765;
}


double log2(double x) {
    // 1 / ln(2) = 1.4426950408889634073599246810018921374266459541530
    return log(x) * 1.4426950408889634074;
}


double exp2(double x) {
    // ln(2) = 0.69314718055994530941723212145817656807550013436026
    return exp(x * 0.69314718055994530942);
}


float log10f(float x) { return (float)log10((double)x); }
float log2f(float x)  { return (float)log2((double)x); }
float exp2f(float x)  { return (float)exp2((double)x); }


// log1p(x) = log(1 + x).  For |x| small the naive form loses precision;
// we accept that for now since this is a standalone runtime, not a
// numerics library.
double log1p(double x) {
    // log1p(+-0) is +-0; log(1 + -0) would be +0.
    return isZeroBits(dToBits(x)) ? x : log(1.0 + x);
}
float  log1pf(float x) { return (float)log1p((double)x); }


// expm1(x) = exp(x) - 1.  Same loss-of-precision caveat near 0.
double expm1(double x) {
    // expm1(+-0) is +-0; exp(-0) - 1 would be +0.  expm1(-inf) = -1 and
    // expm1(+inf) = +inf come through exp.
    return isZeroBits(dToBits(x)) ? x : exp(x) - 1.0;
}
float  expm1f(float x) { return (float)expm1((double)x); }


// ---- hypot ---------------------------------------------------------
//
// hypot(x, y) = sqrt(x*x + y*y), with both operands first scaled (on the
// bits, exactly) by the power of two that brings the larger into [1, 2),
// so neither square can overflow or underflow: hypot(1e200, 1e200) was
// +inf and hypot(1e-200, 1e-200) was 0.  The result is scaled back with
// dBuild, which rounds into the subnormals.  A smaller operand more than
// HYPOT_SPAN binary orders below the larger cannot change the rounded
// result.  C99 F.9.4.3: an infinite operand gives +inf even when the
// other is a NaN.
#define HYPOT_SPAN 60

double hypot(double x, double y) {
    uint64_t xa = dToBits(x) & ~D_SIGN;
    uint64_t ya = dToBits(y) & ~D_SIGN;
    uint64_t t;
    uint64_t mx;
    uint64_t my;
    uint64_t mr;
    int      ex;
    int      ey;
    int      er;
    double   sx;
    double   sy;
    if (xa == D_INF || ya == D_INF) {
        return __builtin_inf();
    }
    if (xa > D_INF || ya > D_INF) {
        return x + y;                   // a NaN, quieted
    }
    if (xa < ya) {
        t  = xa;
        xa = ya;
        ya = t;
    }
    if (ya == 0) {
        return dFromBits(xa);
    }
    mx = dUnpack(xa, &ex);
    my = dUnpack(ya, &ey);
    if (ex - ey > HYPOT_SPAN) {
        return dFromBits(xa);
    }
    sx = dFromBits(D_ONE | (mx & D_MANT));
    sy = dFromBits(((uint64_t)(D_BIAS + ey - ex) << D_MBITS) | (my & D_MANT));
    mr = dUnpack(dToBits(sqrt(sx * sx + sy * sy)), &er);
    return dBuild(0, mr, (long)er + ex);
}


float hypotf(float x, float y) {
    return (float)hypot((double)x, (double)y);
}


// ---- cbrt ----------------------------------------------------------
//
// Newton-Raphson for cube root: r_{n+1} = (2*r_n + a/r_n²) / 3.
// Converges quadratically; 8 steps are enough on [1, 8).
// Implemented WITHOUT calling pow because clang treats pow as a
// known builtin and either inlines it (with bad fold of pow(x,1/3))
// or DCEs the call entirely (cbrt body collapses to "return 0").
double cbrt(double x) {
    uint64_t xb = dToBits(x);
    // cbrt(+-inf) = +-inf and a NaN comes back quieted (x + x does both;
    // the iteration below turned inf into inf / inf = NaN); cbrt(+-0) = +-0.
    if (isNonFinite(xb)) {
        return x + x;
    }
    if (isZeroBits(xb)) {
        return x;
    }
    // x = +-a * 2^(3 k) with a in [1, 8), so that r * r stays in range
    // (cbrt(1e-200) was +inf) and the guess is never far off.
    int e;
    uint64_t m = dUnpack(xb & ~D_SIGN, &e);
    int k = (e + 1200) / 3 - 400;           // rounded down
    double a = dFromBits(((uint64_t)(D_BIAS + e - 3 * k) << D_MBITS) | (m & D_MANT));
    double r = 1.5;
    for (int i = 0; i < 8; i++) {
        r = (2.0 * r + a / (r * r)) * (1.0 / 3.0);
    }
    return dFromBits((dToBits(r) + ((uint64_t)(int64_t)k << D_MBITS)) | (xb & D_SIGN));
}


float cbrtf(float x) {
    return (float)cbrt((double)x);
}


// ---- C99/C11 additions ---------------------------------------------
// Most reduce to existing primitives (log/exp/sqrt/floor/round/ldexp).
// The fused-multiply-add fma() is implemented as plain x*y+z because
// softFloat/softDouble round each operation independently — true fused
// rounding would require an extended-precision multiplier we don't
// have.  Callers who depend on extra precision must use Kahan summation
// or similar.

// From 2^28 up, x * x + 1 (or - 1) is x * x and log(x + sqrt(x * x)) is
// log(2x) = log(x) + ln 2; computing it that way also keeps x * x from
// overflowing (asinh(1e200) and acosh(1e200) were +inf).
#define HYPER_BIG 0x41B0000000000000ULL

// asinh is odd, so it runs on |x| and takes x's sign: log(x + sqrt(x * x
// + 1)) for a negative x cancels to log(0) = -inf (asinh(-1e10) was -inf,
// asinh(-inf) NaN, asinh(-0) +0).
double asinh(double x) {
    uint64_t b  = dToBits(x);
    uint64_t a  = b & ~D_SIGN;
    double   ax = dFromBits(a);
    double   r;
    if (isZeroBits(b)) {
        return x;
    }
    if (isNonFinite(b)) {
        return x + x;
    }
    if (a >= HYPER_BIG) {
        r = log(ax) + M_LN2;
    } else {
        r = log(ax + sqrt(ax * ax + 1.0));
    }
    return (b >> 63) ? -r : r;
}


// acosh(x) = log(x + sqrt(x*x - 1)) for x >= 1, NaN below 1 (and for a
// NaN: the big-x branch takes it, as its bits compare above HYPER_BIG).
double acosh(double x) {
    if (x < 1.0) return __builtin_nanf("");
    if (dToBits(x) >= HYPER_BIG) {
        return log(x) + M_LN2;
    }
    return log(x + sqrt(x * x - 1.0));
}


double atanh(double x) {
    // atanh(x) = 0.5 * log((1+x)/(1-x)) for |x| < 1.  Returns +/-inf
    // at x = +/-1 and NaN outside [-1, 1]; atanh(+-0) is +-0 (the formula
    // gives +0 for both).
    if (isZeroBits(dToBits(x))) return x;
    if (x >= 1.0)  return (x == 1.0)  ?  __builtin_inff() : __builtin_nan("");
    if (x <= -1.0) return (x == -1.0) ? -__builtin_inff() : __builtin_nan("");
    return 0.5 * log((1.0 + x) / (1.0 - x));
}


float asinhf(float x) { return (float)asinh((double)x); }
float acoshf(float x) { return (float)acosh((double)x); }
float atanhf(float x) { return (float)atanh((double)x); }


double fma(double x, double y, double z) {
    // Not actually fused — we round x*y then add z, so the result may
    // differ from a true FMA in the low bit.  Adequate for portable
    // code that uses fma() as a hint rather than a precision guarantee.
    return x * y + z;
}


float fmaf(float x, float y, float z) { return (float)fma((double)x, (double)y, (double)z); }


double nan(const char *tagp) {
    (void)tagp;   // No tagged NaNs — return the canonical quiet NaN.
    return __builtin_nanf("");
}


float nanf(const char *tagp) { (void)tagp; return __builtin_nanf(""); }


// IEEE 754 remainder: x - n*y where n = x/y rounded to nearest, ties to
// even.  Exact, like fmod, which it starts from (fdlibm's method): r =
// fmod(x, 2|y|) is x - n*y for the even n just below, then one or two
// subtractions of |y| (exact: r is within a factor of two of |y|) land on
// the nearest, ties going to the even n.  A |y| so small that |y| / 2 is
// subnormal is scaled up first (ldexp is exact), because half of it may not
// be representable.  x - rint(x / y) * y, used before,
// rounded x / y (remainder(1e20, 0.1) was off by units of 0.1) and gave
// remainder(-4, 2) = +0, not -0: a zero result takes x's sign.  C99
// F.9.7.2: a NaN operand, an infinite x or a zero y give NaN;
// remainder(x, +-inf) is x for a finite x.
#define REM_SCALE 64

double remainder(double x, double y) {
    uint64_t xb     = dToBits(x);
    uint64_t yb     = dToBits(y);
    uint64_t sign   = xb & D_SIGN;
    uint64_t ya     = yb & ~D_SIGN;
    int      scaled = ya < D_TINY2;
    double   ay     = dFromBits(ya);
    double   r;
    double   half;
    if (isNonFinite(xb) || isNonFinite(yb) || isZeroBits(yb)) {
        return fmodSpecial(x, y);
    }
    r = (ya < D_HUGE2) ? fmod(x, ldexp(ay, 1)) : x;
    r = fabs(r);
    if (scaled) {
        r  = ldexp(r, REM_SCALE);
        ay = ldexp(ay, REM_SCALE);
    }
    half = ay * 0.5;
    if (r > half) {
        r = r - ay;
        if (r >= half) {
            r = r - ay;
        }
    }
    if (scaled) {
        r = ldexp(r, -REM_SCALE);
    }
    return dFromBits(dToBits(r) ^ sign);
}


float remainderf(float x, float y) { return (float)remainder((double)x, (double)y); }


// rint / nearbyint round in the current rounding mode, which is always
// to nearest, ties to even, here (the soft-float ignores fesetround).  They
// used to be round(), which rounds ties away from zero (rint(2.5) was 3).
// Done on the bits, like floor: the fraction bits below the unit are
// dropped, and one unit is added when they exceed half a unit or equal it
// with an odd integer part.  A carry out of the mantissa steps the
// exponent, which is exactly the next power of two.
double rint(double x) {
    uint64_t b = dToBits(x);
    int e = (int)((topWord(b) >> 4) & 0x7FFu) - 1023;
    if (e >= 52) {
        return x + 0.0;                 // integer, infinity or NaN (quieted)
    }
    uint64_t sign = b & D_SIGN;
    if (e < 0) {
        // |x| < 1: +-0 up to a half (ties go to the even 0), +-1 above it.
        uint64_t mag = b & ~D_SIGN;
        return dFromBits(sign | ((mag > 0x3FE0000000000000ULL) ? D_ONE : 0));
    }
    uint64_t unit = (uint64_t)1 << (52 - e);
    uint64_t half = unit >> 1;
    uint64_t frac = b & (unit - 1);
    b &= ~(unit - 1);
    // For e == 0 the unit bit is the exponent's lowest bit, which is 1 for
    // 1023: the integer part 1 is odd, as it should be.
    if (frac > half || (frac == half && (b & unit))) {
        b += unit;
    }
    return dFromBits(b);
}
NO_SHRINK(rint) float rintf(float x) { return (float)rint((double)x); }
double nearbyint(double x)   { return rint(x); }
NO_SHRINK(rint) float nearbyintf(float x) { return (float)rint((double)x); }


long lround(double x) {
    return (long)round(x);
}


long lroundf(float x) {
    return (long)roundf(x);
}


long lrint(double x) {
    return (long)rint(x);
}


long lrintf(float x) {
    return (long)rintf(x);
}


double scalbn(double x, int n)        { return ldexp(x, n); }
float  scalbnf(float  x, int n)       { return ldexpf(x, n); }
double scalbln(double x, long n)      { return ldexp(x, (int)n); }
float  scalblnf(float  x, long n)     { return ldexpf(x, (int)n); }


// fpclassify on the bits, in the argument's own width (math.h's macro
// sends a float to __fpclassify_f).  Subnormals are FP_SUBNORMAL: a double
// one used to be FP_NORMAL (nothing told them apart), and a float one
// FP_ZERO, because the widening to double flushed it to zero first.
int fpclassify(double x) {
    uint64_t b = dToBits(x);
    unsigned e = (topWord(b) >> 4) & 0x7FFu;
    if (e == 0x7FFu) {
        return (b & D_MANT) ? FP_NAN : FP_INFINITE;
    }
    if (e != 0u) {
        return FP_NORMAL;
    }
    return isZeroBits(b) ? FP_ZERO : FP_SUBNORMAL;
}


int __fpclassify_f(float x) {
    uint32_t b = fToBits(x);
    uint32_t e = (b >> F_MBITS) & F_EXP;
    if (e == F_EXP) {
        return (b & F_MANT) ? FP_NAN : FP_INFINITE;
    }
    if (e != 0u) {
        return FP_NORMAL;
    }
    return (b & ~F_SIGN) ? FP_SUBNORMAL : FP_ZERO;
}
