// Real double-precision IEEE 754 soft-float for the W65816.  Treats
// a `double` as `unsigned long long` (64-bit) and operates on its
// bit pattern.  Returns by-value at the i64 ABI A:X:Y:DP[$F0].
//
// Earlier attempts crashed the Register Coalescer; the greedy
// regalloc landing fixed the underlying register pressure problem.
// Each routine is broken into small helpers to keep frames shallow.

// Local typedefs (no stdint.h — clang's host stdint pulls glibc).
typedef unsigned long long u64;
typedef long long          s64;
typedef unsigned long      u32;
typedef long               s32;
typedef unsigned int       u16;
typedef int                s16;
typedef unsigned char      u8;

#define DSIGN_BIT  0x8000000000000000ULL
#define DEXP_MASK  0x7FF0000000000000ULL
#define DMANT_MASK 0x000FFFFFFFFFFFFFULL
#define DMANT_LEAD 0x0010000000000000ULL
#define DEXP_SHIFT 52
#define DEXP_BIAS  1023

static inline u64 dpack(u64 sign, s16 exp, u64 mant) {
    if (mant == 0) return sign;
    u64 e = (u64)(exp + DEXP_BIAS);
    if (e >= 2047) {
        // Overflow → infinity.
        return sign | DEXP_MASK;
    }
    if ((s16)e <= 0) {
        // Underflow → zero (flush-to-zero, no subnormals).
        return sign;
    }
    return sign | (e << DEXP_SHIFT) | (mant & DMANT_MASK);
}

// Decompose `x` into sign / unbiased-exp / mantissa-with-leading-bit.
// Returns the class: 0=zero, 1=normal, 2=infinity, 3=NaN.
static u16 dclass(u64 x, u64 *out_sign, s16 *out_exp, u64 *out_mant) {
    *out_sign = x & DSIGN_BIT;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    u64 m = x & DMANT_MASK;
    if (e == 0) {
        *out_exp = 0;
        *out_mant = 0;
        return 0;
    }
    if (e == 0x7FF) {
        *out_exp = 0x7FF;
        *out_mant = m;
        return (m == 0) ? 2 : 3;
    }
    *out_exp = e - DEXP_BIAS;
    *out_mant = m | DMANT_LEAD;
    return 1;
}

u64 __adddf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    if (ca == 0) return b;
    if (cb == 0) return a;
    // Align mantissas to common exponent.
    if (ea > eb) {
        s16 d = ea - eb;
        if (d > 54) return a;
        mb >>= d;
        eb = ea;
    } else if (eb > ea) {
        s16 d = eb - ea;
        if (d > 54) return b;
        ma >>= d;
        ea = eb;
    }
    u64 mr;
    u64 sr;
    if (sa == sb) {
        mr = ma + mb;
        sr = sa;
    } else {
        if (ma >= mb) {
            mr = ma - mb;
            sr = sa;
        } else {
            mr = mb - ma;
            sr = sb;
        }
    }
    if (mr == 0) return 0;
    // Renormalize.
    while ((mr & DMANT_LEAD) == 0 && (mr & ~DMANT_MASK) == 0) {
        mr <<= 1;
        ea--;
    }
    while (mr & ~(DMANT_LEAD | DMANT_MASK)) {
        mr >>= 1;
        ea++;
    }
    return dpack(sr, ea, mr);
}

u64 __subdf3(u64 a, u64 b) {
    return __adddf3(a, b ^ DSIGN_BIT);
}

u64 __negdf2(u64 a) {
    return a ^ DSIGN_BIT;
}

u64 __muldf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    u64 sr = sa ^ sb;
    if (ca == 0 || cb == 0) return sr;
    // Truncated 64*64 → high-64 product via 32*32 partials.  We only
    // need the upper bits of the 106-bit product because the mantissas
    // are 53 bits each.
    u32 alo = (u32)ma;
    u32 ahi = (u32)(ma >> 32);
    u32 blo = (u32)mb;
    u32 bhi = (u32)(mb >> 32);
    u64 ll = (u64)alo * (u64)blo;
    u64 lh = (u64)alo * (u64)bhi;
    u64 hl = (u64)ahi * (u64)blo;
    u64 hh = (u64)ahi * (u64)bhi;
    u64 mid = lh + hl + (ll >> 32);
    u64 prod_hi = hh + (mid >> 32);
    s16 er = ea + eb;
    while (prod_hi & ~(DMANT_LEAD | DMANT_MASK)) {
        prod_hi >>= 1;
        er++;
    }
    while ((prod_hi & DMANT_LEAD) == 0 && prod_hi != 0) {
        prod_hi <<= 1;
        er--;
    }
    return dpack(sr, er, prod_hi);
}

u64 __divdf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    u64 sr = sa ^ sb;
    if (ca == 0) return sr;
    if (cb == 0) return sr | DEXP_MASK;  // div-by-zero → inf
    // Long division: shift a left by 11 to make room for quotient bits.
    u64 q = 0;
    u64 r = ma;
    for (int i = 0; i < 53; i++) {
        r <<= 1;
        q <<= 1;
        if (r >= mb) {
            r -= mb;
            q |= 1;
        }
    }
    s16 er = ea - eb;
    while (q & ~(DMANT_LEAD | DMANT_MASK)) {
        q >>= 1;
        er++;
    }
    while ((q & DMANT_LEAD) == 0 && q != 0) {
        q <<= 1;
        er--;
    }
    return dpack(sr, er, q);
}

s16 __cmpdf2(u64 a, u64 b) {
    u64 sa = a & DSIGN_BIT;
    u64 sb = b & DSIGN_BIT;
    if (sa != sb) {
        // Negative < positive (unless both zero).
        if ((a | b) << 1 == 0) return 0;
        return sa ? -1 : 1;
    }
    if (a == b) return 0;
    if (sa) return a < b ? 1 : -1;
    return a < b ? -1 : 1;
}

s16 __unorddf2(u64 a, u64 b) {
    // Returns nonzero if either is NaN.
    u64 ea = (a >> DEXP_SHIFT) & 0x7FF;
    u64 eb = (b >> DEXP_SHIFT) & 0x7FF;
    if (ea == 0x7FF && (a & DMANT_MASK) != 0) return 1;
    if (eb == 0x7FF && (b & DMANT_MASK) != 0) return 1;
    return 0;
}

s16 __eqdf2(u64 a, u64 b) { return __cmpdf2(a, b) != 0; }
s16 __nedf2(u64 a, u64 b) { return __cmpdf2(a, b) != 0; }
s16 __ltdf2(u64 a, u64 b) { return __cmpdf2(a, b) <  0; }
s16 __ledf2(u64 a, u64 b) { return __cmpdf2(a, b) <= 0; }
s16 __gtdf2(u64 a, u64 b) { return __cmpdf2(a, b) >  0; }
s16 __gedf2(u64 a, u64 b) { return __cmpdf2(a, b) >= 0; }

// double <-> float conversions.
u64 __extendsfdf2(u32 x) {
    u64 sign = ((u64)x & 0x80000000UL) << 32;
    s16 e = (s16)((x >> 23) & 0xFF);
    u32 m = x & 0x7FFFFFUL;
    if (e == 0) return sign;
    if (e == 0xFF) {
        return sign | DEXP_MASK | ((u64)m << 29);
    }
    s16 unbiased = e - 127;
    return dpack(sign, unbiased, ((u64)m << 29) | DMANT_LEAD);
}

u32 __truncdfsf2(u64 x) {
    u64 sign = (x & DSIGN_BIT) >> 32;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    u64 m = x & DMANT_MASK;
    if (e == 0) return (u32)sign;
    if (e == 0x7FF) {
        return (u32)sign | 0x7F800000UL | (u32)(m >> 29);
    }
    s16 unbiased = e - DEXP_BIAS;
    s16 fexp = unbiased + 127;
    if (fexp >= 255) return (u32)sign | 0x7F800000UL;
    if (fexp <= 0) return (u32)sign;
    return (u32)sign | ((u32)fexp << 23) | (u32)((m >> 29) & 0x7FFFFFUL);
}

// double <-> integer conversions.
u64 __floatsidf(s32 x) {
    if (x == 0) return 0;
    u64 sign = (x < 0) ? DSIGN_BIT : 0;
    u64 m = (u64)((x < 0) ? -x : x);
    s16 e = 0;
    while ((m & DMANT_LEAD) == 0) { m <<= 1; e--; }
    e += 31 + 21;  // shift to put bit-31 at bit-52
    return dpack(sign, e, m);
}


u64 __floatunsidf(u32 x) {
    if (x == 0) return 0;
    u64 m = (u64)x;
    s16 e = 0;
    while ((m & DMANT_LEAD) == 0) { m <<= 1; e--; }
    e += 31 + 21;
    return dpack(0, e, m);
}

s32 __fixdfsi(u64 x) {
    u64 sign = x & DSIGN_BIT;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    if (e == 0) return 0;
    if (e == 0x7FF) return sign ? (s32)0x80000000 : 0x7FFFFFFF;
    s16 unbiased = e - DEXP_BIAS;
    if (unbiased < 0) return 0;
    if (unbiased > 30) return sign ? (s32)0x80000000 : 0x7FFFFFFF;
    u64 m = (x & DMANT_MASK) | DMANT_LEAD;
    s16 shift = 52 - unbiased;
    if (shift >= 0) m >>= shift; else m <<= -shift;
    return sign ? -(s32)m : (s32)m;
}
