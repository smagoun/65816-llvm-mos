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

// Carry the high 64 bits of a 128-bit product in `hi` and the low 64
// in `lo`.  Carry bit indicates whether the leading bit was at 105
// (caller must increment exponent).
typedef struct {
    u64 mantissa;
    u16 carry;
} MantCarryT;

// 64x64 -> 128-bit product, returned as a packed u64 pair.  Returns
// the high 64 bits in the high u64 of the .mantissa lane is not
// possible — instead, we shift in-line and return the aligned mantissa
// directly.  Splitting keeps register pressure low enough for greedy
// regalloc on the single-A W65816.
//
// Inlinable on purpose: passing a pointer to a stack local across a
// noinline boundary lowers to `sta (d,s),y` which uses DBR-relative
// addressing — broken under DBR != 0 (e.g. after a bank switch).
// Keeping these inline keeps the stores within the caller's frame.
static inline u64 mulhi64Aligned(u64 ma, u64 mb, u16 *out_carry) {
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
    u64 prod_lo = (ll & 0xFFFFFFFFULL) | ((mid & 0xFFFFFFFFULL) << 32);
    if (prod_hi & (1ULL << 41)) {
        *out_carry = 1;
        return (prod_hi << 11) | (prod_lo >> 53);
    }
    *out_carry = 0;
    return (prod_hi << 12) | (prod_lo >> 52);
}

u64 __muldf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    u64 sr = sa ^ sb;
    if (ca == 0 || cb == 0) return sr;
    u16 carry;
    u64 mr = mulhi64Aligned(ma, mb, &carry);
    s16 er = ea + eb + (s16)carry;
    return dpack(sr, er, mr);
}

u64 __divdf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    u64 sr = sa ^ sb;
    if (ca == 0) return sr;
    if (cb == 0) return sr | DEXP_MASK;  // div-by-zero → inf
    // Long division: handle the leading quotient bit explicitly (since
    // we need to "consume" the dividend's leading 1 by subtracting),
    // then generate 52 more fractional bits by shifting r left and
    // testing.  The previous shift-and-test-only loop over-counted
    // when r == mb after subtraction (e.g. 2.0/1.0 returned ~4.0).
    s16 er = ea - eb;
    // Normalize so the dividend is in [mb, 2*mb).  This ensures the
    // leading quotient bit will land at position 52 below.
    if (ma < mb) {
        ma <<= 1;
        er--;
    }
    // Handle the leading quotient bit explicitly.
    u64 q = DMANT_LEAD;
    u64 r = ma - mb;
    // Compute 52 more fractional bits via standard shift-test-subtract.
    for (int i = 51; i >= 0; i--) {
        r <<= 1;
        if (r >= mb) {
            r -= mb;
            q |= (1ULL << i);
        }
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
