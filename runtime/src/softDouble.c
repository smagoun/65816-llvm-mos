// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Real double-precision IEEE 754 soft-float for the W65816.  Treats
// a `double` as `unsigned long long` (64-bit) and operates on its
// bit pattern.  Returns by-value at the i64 ABI A:X:Y:DP[$F0].
//
// Earlier attempts crashed the Register Coalescer; the greedy
// regalloc landing fixed the underlying register pressure problem.
// Each routine is broken into small helpers to keep frames shallow.
//
// NaN and infinity follow IEEE 754 and compiler-rt's libcall contract,
// as softFloat.c does: a NaN operand comes back quieted with its payload
// kept, invalid operations return the default NaN, and comparisons with a
// NaN are unordered.  Double to integer saturates: NaN converts to 0,
// +inf and too-large values to the maximum, -inf and too-negative values
// to the minimum (0 for unsigned).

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
#define DQUIET_BIT  0x0008000000000000ULL  // mantissa MSB: set = quiet NaN
#define DDEFAULT_NAN 0x7FF8000000000000ULL // what an invalid op returns
#define DPC_ZERO    0                      // dclass results
#define DPC_NORMAL  1
#define DPC_INF     2
#define DPC_NAN     3
#define DPC_SPECIAL 2                      // set for inf and NaN only
// The special-value paths are kept out of line: inlined, they grew the
// hot functions' frames and the compiler speculated their tests into the
// normal path.
#define COLD __attribute__((noinline))

COLD s16 __unorddf2(u64 a, u64 b);
u64 __adddf3(u64 a, u64 b);
u64 __muldf3(u64 a, u64 b);
u64 __divdf3(u64 a, u64 b);

// Round m * 2^(exp - 55), leading 1 at bit 55 and exp below the normal
// range, into a subnormal or zero: once, from the bits the operation still
// has.  A carry into bit 52 makes it the smallest normal value.
static COLD u64 dunder(u64 sign, s16 exp, u64 m) {
    s16 drop = 1 - DEXP_BIAS - exp + 3;
    if (drop > 57) return sign;             // under half the smallest one
    u64 q = m >> drop;
    u64 half = 1ULL << (drop - 1);
    u64 rest = m & (half + half - 1);
    if (rest > half || (rest == half && ((u16)q & 1))) q++;
    return sign | q;
}

// Pack sign / unbiased-exp / mantissa-with-leading-bit into IEEE-754
// double.  Returns sign for zero, sign|inf for overflow.  Rounding a second
// time here would be wrong for a subnormal: where one may be inexact, the
// caller goes to dunder first.
static u64 dpack(u64 sign, s16 exp, u64 mant) {
    if (mant == 0) return sign;
    s16 eS = exp + DEXP_BIAS;
    if (eS <= 0) return dunder(sign, exp, mant << 3);
    if (eS >= 2047) return sign | DEXP_MASK;
    return sign | (mant & DMANT_MASK) | ((u64)(u16)eS << DEXP_SHIFT);
}

// Decompose `x` into sign / unbiased-exp / mantissa-with-leading-bit.
// Returns the class: 0=zero, 1=normal, 2=infinity, 3=NaN.  A subnormal comes
// back as a zero: the callers tell the two apart, out of line.  Normalizing
// it here made every operation up to 60% slower.
//
// Kept inline: passing pointer args from a noinline boundary lowers to
// `sta (d,s),y` (DBR-relative) — broken under DBR != 0.  Inlining keeps
// the stores within the caller's frame.  See feedback_dbr_ptr_deref_spill.md.
static u16 dclass(u64 x, u64 *out_sign, s16 *out_exp, u64 *out_mant) {
    *out_sign = x & DSIGN_BIT;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    u64 m = x & DMANT_MASK;
    if (e == 0) {
        *out_exp = 0;
        *out_mant = 0;
        return DPC_ZERO;
    }
    if (e == 0x7FF) {
        *out_exp = 0x7FF;
        *out_mant = m;
        return (m == 0) ? DPC_INF : DPC_NAN;
    }
    *out_exp = e - DEXP_BIAS;
    *out_mant = m | DMANT_LEAD;
    return DPC_NORMAL;
}

// x * 2^n for a finite x, n at most 64 either way.
static COLD u64 dscale(u64 x, s16 n) {
    u64 sign = x & DSIGN_BIT;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    u64 m = x & DMANT_MASK;
    if (e != 0) {
        m |= DMANT_LEAD;
    } else {
        if (m == 0) return x;
        e = 1;
        while (((u16)(m >> 48) & 0x10) == 0) {
            m <<= 1;
            e--;
        }
    }
    return dpack(sign, e - DEXP_BIAS + n, m);
}

// The exponent field.
#define DFIELD(x) ((s16)((u16)((x) >> 48) & 0x7FF0) >> 4)

// a op b when an operand is a zero, a subnormal, an infinity or a NaN, apart from the
// zero cases the hot routines answer themselves (op: DSP_ADD / DSP_MUL /
// DSP_DIV).  One out-of-line routine for all three keeps the rarely used
// code small, and it reclassifies the operands itself so the call sites
// stay small: bigger ones perturbed the hot routines' register allocation
// enough to cost the ordinary path 2-4%.
//
// With a subnormal operand the same operation is done on operands moved into
// the normal range, by powers of two that leave the result as it is.
#define DSP_ADD 0
#define DSP_MUL 1
#define DSP_DIV 2
static COLD u64 dpSpecial(u16 op, u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    // The first NaN operand wins, quieted; keeping its payload lets a
    // NaN's origin survive arithmetic.
    if (ca == DPC_NAN) return a | DQUIET_BIT;
    if (cb == DPC_NAN) return b | DQUIET_BIT;
    u64 sign = (a ^ b) & DSIGN_BIT;
    if (ca == DPC_ZERO && (a << 1) != 0) ca = DPC_NORMAL;
    if (cb == DPC_ZERO && (b << 1) != 0) cb = DPC_NORMAL;
    s16 fa = DFIELD(a);
    s16 fb = DFIELD(b);
    if (op == DSP_ADD) {
        // Opposite infinities cancel to nothing representable: invalid.
        if (ca == DPC_INF) return (cb == DPC_INF && sign) ? DDEFAULT_NAN : a;
        if (cb == DPC_INF) return b;
        // 0 + 0 is -0 only when both are -0 (round to nearest).
        if (ca == DPC_ZERO) return (cb == DPC_ZERO) ? (a & b & DSIGN_BIT) : b;
        if (cb == DPC_ZERO) return a;
        // Next to a large number a subnormal is nothing.  Else the sum is
        // exact if it is a subnormal, so scaling it back does not round.
        if (fa > 1900) return a;
        if (fb > 1900) return b;
        return dscale(__adddf3(dscale(a, 64), dscale(b, 64)), -64);
    }
    if (op == DSP_MUL) {
        // 0 * inf has no meaningful magnitude: invalid.
        if (ca == DPC_INF || cb == DPC_INF) {
            return (ca == DPC_ZERO || cb == DPC_ZERO) ? DDEFAULT_NAN : (sign | DEXP_MASK);
        }
        if (ca == DPC_ZERO || cb == DPC_ZERO) return sign;
        // One goes up and the other down, if there is room; if not, the
        // product is far too small.
        if (fa == 0) return fb <= 64 ? sign : __muldf3(dscale(a, 64), dscale(b, -64));
        return fa <= 64 ? sign : __muldf3(dscale(a, -64), dscale(b, 64));
    }
    if (ca == DPC_INF) return (cb == DPC_INF) ? DDEFAULT_NAN : (sign | DEXP_MASK);
    if (cb == DPC_INF) return sign;  // finite / inf = signed zero
    // x / 0 is a signed infinity, but 0 / 0 is invalid.
    if (cb == DPC_ZERO) return (ca == DPC_ZERO) ? DDEFAULT_NAN : (sign | DEXP_MASK);
    if (ca == DPC_ZERO) return sign;
    if (fa > 2046 - 64) return sign | DEXP_MASK;
    if (fb > 2046 - 64) return sign;
    return __divdf3(dscale(a, 64), dscale(b, 64));
}

u64 __adddf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    // x + 0 and 0 + x stay fast; every other zero, subnormal, infinity or
    // NaN case goes out of line.
    if (ca == DPC_ZERO) return (cb == DPC_NORMAL && (a << 1) == 0) ? b : dpSpecial(DSP_ADD, a, b);
    if (cb == DPC_ZERO) return (ca == DPC_NORMAL && (b << 1) == 0) ? a : dpSpecial(DSP_ADD, a, b);
    if (__builtin_expect((ca | cb) & DPC_SPECIAL, 0)) return dpSpecial(DSP_ADD, a, b);
    // Shift mantissas left by 3 to reserve guard / round / sticky bits
    // below position 0.  Lead bit is now at position 55 instead of 52.
    // The sticky bit is preserved by ORing it into the LSB whenever a
    // significant bit would otherwise be shifted off the right side
    // (during alignment or post-add normalization).  At the end, RNE
    // rounds based on bits 2..0 (guard, round, sticky) and shifts back.
    ma <<= 3;
    mb <<= 3;
    // Align mantissas to common exponent.  The smaller-exp operand is
    // shifted right; bits shifted past position 0 become sticky.
    if (ea > eb) {
        s16 d = ea - eb;
        if (d > 56) return a;
        u64 sticky = 0;
        if (d > 3) {
            u64 mask = (d >= 64) ? ~0ULL : ((1ULL << d) - 1);
            sticky = (mb & mask) ? 1 : 0;
        }
        mb = (d >= 64) ? 0 : (mb >> d);
        mb |= sticky;
        eb = ea;
    } else if (eb > ea) {
        s16 d = eb - ea;
        if (d > 56) return b;
        u64 sticky = 0;
        if (d > 3) {
            u64 mask = (d >= 64) ? ~0ULL : ((1ULL << d) - 1);
            sticky = (ma & mask) ? 1 : 0;
        }
        ma = (d >= 64) ? 0 : (ma >> d);
        ma |= sticky;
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
    // Renormalize.  Lead bit should land at position 55 (= 52 + 3 GRS).
    // Right-shift first to bring an over-wide sum back in range; then
    // left-shift if subtraction left the lead below 55.  Reverse order
    // would shift an over-wide value out of u64 range entirely.
    // Use if + do-while because pure `while (cond) body` triggers a
    // backend bug in the left-shift renormalize path: subtraction
    // cases (different signs) lose their result (7+(-8) → -0 instead
    // of -1).  do-while is unaffected (test-after-body).
    if (mr & ~((1ULL << 56) - 1)) {
        do {
            u64 sticky_bit = mr & 1;
            mr = (mr >> 1) | sticky_bit;
            ea++;
        } while (mr & ~((1ULL << 56) - 1));
    }
    if ((mr & (1ULL << 55)) == 0 && mr != 0) {
        do {
            mr <<= 1;
            ea--;
        } while ((mr & (1ULL << 55)) == 0 && mr != 0);
    }
    // Round to nearest, ties to even.  Bits 0/1 are sticky+round, bit 2
    // is guard, bit 3 is mantissa LSB.
    int guard  = (int)((mr >> 2) & 1);
    int sticky = (int)(mr & 0x3);
    int lsb    = (int)((mr >> 3) & 1);
    mr >>= 3;  // drop GRS bits to get the 53-bit mantissa
    if (guard && (sticky || lsb)) {
        mr++;
        if (mr & (1ULL << 53)) {
            mr >>= 1;
            ea++;
        }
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
//
// out_round encodes the round bits as (guard << 1) | sticky.  Caller
// uses these for round-to-nearest-even.
static inline u64 mulhi64Aligned(u64 ma, u64 mb,
                                 u16 *out_carry, u16 *out_round) {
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
        // Lead-at-105 case: shift right 53 within full product.  The
        // bit at prod_lo position 52 is the guard; bits 0..51 are sticky.
        *out_carry = 1;
        u16 guard = (u16)((prod_lo >> 52) & 1);
        u16 sticky = (u16)((prod_lo & ((1ULL << 52) - 1)) != 0);
        *out_round = (guard << 1) | sticky;
        return (prod_hi << 11) | (prod_lo >> 53);
    }
    // Lead-at-104 case: shift right 52.  Guard at prod_lo bit 51,
    // sticky = OR of bits 0..50.
    *out_carry = 0;
    u16 guard = (u16)((prod_lo >> 51) & 1);
    u16 sticky = (u16)((prod_lo & ((1ULL << 51) - 1)) != 0);
    *out_round = (guard << 1) | sticky;
    return (prod_hi << 12) | (prod_lo >> 52);
}

u64 __muldf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    u64 sr = sa ^ sb;
    // x * 0 and 0 * x stay fast; every other zero, infinity or NaN case
    // goes out of line.
    if (ca == DPC_ZERO && cb == DPC_NORMAL && (a << 1) == 0) return sr;
    if (cb == DPC_ZERO && ca == DPC_NORMAL && (b << 1) == 0) return sr;
    if (__builtin_expect(ca != DPC_NORMAL || cb != DPC_NORMAL, 0)) return dpSpecial(DSP_MUL, a, b);
    u16 carry;
    u16 round_bits;
    u64 mr = mulhi64Aligned(ma, mb, &carry, &round_bits);
    s16 er = ea + eb + (s16)carry;
    if (__builtin_expect(er <= -DEXP_BIAS, 0)) {
        return dunder(sr, er, (mr << 3) | ((round_bits & 2) << 1) | (round_bits & 1));
    }
    // Round to nearest, ties to even.
    int guard = (round_bits >> 1) & 1;
    int sticky = round_bits & 1;
    if (guard && (sticky || (mr & 1))) {
        mr++;
        if (mr & (1ULL << 53)) {
            mr >>= 1;
            er++;
        }
    }
    return dpack(sr, er, mr);
}

u64 __divdf3(u64 a, u64 b) {
    u64 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = dclass(a, &sa, &ea, &ma);
    u16 cb = dclass(b, &sb, &eb, &mb);
    u64 sr = sa ^ sb;
    // 0 / x stays fast; every other zero, infinity or NaN case goes out of
    // line.
    if (ca == DPC_ZERO && cb == DPC_NORMAL && (a << 1) == 0) return sr;
    if (__builtin_expect(ca != DPC_NORMAL || cb != DPC_NORMAL, 0)) return dpSpecial(DSP_DIV, a, b);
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
    // Round to nearest, ties to even.  Generate one extra bit (the
    // "guard"), examine the remainder for any non-zero "sticky" tail,
    // and round q up when guard=1 and (sticky || (q & 1)).  Without
    // this we'd be truncate-toward-zero, off by 1 ULP from gcc's RNE
    // result on cases like 1.5/2.5.
    r <<= 1;
    int guard = (r >= mb) ? 1 : 0;
    if (guard) r -= mb;
    int sticky = (r != 0) ? 1 : 0;
    if (__builtin_expect(er <= -DEXP_BIAS, 0)) {
        return dunder(sr, er, (q << 3) | (guard << 2) | sticky);
    }
    if (guard && (sticky || (q & 1))) {
        q++;
        if (q & (1ULL << 53)) {  // mantissa overflow into bit 53 -> renormalize
            q >>= 1;
            er++;
        }
    }
    return dpack(sr, er, q);
}

// Order of a against b: -1, 0 or 1.  Neither may be a NaN.  Infinities
// need no case of their own: their bit patterns are the largest
// magnitudes.
static s16 dorder(u64 a, u64 b) {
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

// 1 when a or b might be a NaN: only an all-ones exponent can be one.
// With the sign forced on, a top word of 0xFFF0 or more has all exponent
// bits set.  Spelled as a 16-bit compare because the equivalent mask test
// is widened by the optimizer into a 64-bit one, several times dearer.
static u16 dmaybeNan(u64 a, u64 b) {
    return ((u16)(a >> 48) | 0x8000) >= 0xFFF0 ||
           ((u16)(b >> 48) | 0x8000) >= 0xFFF0;
}

// 1 when x is a NaN: its magnitude is above infinity's.
static u16 disNan(u64 x) {
    return (x & ~DSIGN_BIT) > DEXP_MASK;
}

// Order of a against b, or `unord` when either is a NaN.  Forced inline
// into each helper, and the NaN test kept inline behind the cheap screen:
// a call anywhere in a helper stops the stack-slot promotion that keeps
// the ordinary compare fast.
static inline __attribute__((always_inline)) s16 dcmp(u64 a, u64 b, s16 unord) {
    if (__builtin_expect(dmaybeNan(a, b), 0) && (disNan(a) || disNan(b))) {
        return unord;
    }
    return dorder(a, b);
}

// 0 when a == b, else 1 (unordered included).  eq / ne only need that,
// and it is less than half the code of the three-way order.
static inline __attribute__((always_inline)) s16 dne(u64 a, u64 b) {
    if (__builtin_expect(dmaybeNan(a, b), 0) && (disNan(a) || disNan(b))) {
        return 1;
    }
    if (a == b) return 0;
    return ((a | b) << 1) != 0;  // +0 == -0
}

s16 __cmpdf2(u64 a, u64 b) {
    return dcmp(a, b, 1);
}

s16 __unorddf2(u64 a, u64 b) {
    // Returns nonzero if either is NaN.
    u64 ea = (a >> DEXP_SHIFT) & 0x7FF;
    u64 eb = (b >> DEXP_SHIFT) & 0x7FF;
    if (ea == 0x7FF && (a & DMANT_MASK) != 0) return 1;
    if (eb == 0x7FF && (b & DMANT_MASK) != 0) return 1;
    return 0;
}

// LLVM's soft-float lowering tests each helper's result against zero with
// the comparison's own operator: a < b is __ltdf2(a, b) < 0, a <= b is
// __ledf2(a, b) <= 0, a >= b is __gedf2(a, b) >= 0.  So the ordered helpers
// return the three-way order, as softFloat.c's do.  They used to return C
// booleans, which made every double `<` false, `>=` always true and `<=`
// inverted (CoreMark's "must run 10 s" check, fmod of a negative quotient
// and asin all went wrong).  For a NaN operand they follow compiler-rt:
// the helpers tested with `< 0` / `<= 0` / `== 0` / `!= 0` (lt, le, eq, ne)
// answer 1, the ones tested with `> 0` / `>= 0` (gt, ge) answer -1, so
// every ordered predicate is false and its negation true.  The unordered
// predicates (ult is !(a >= b), ugt is !(a <= b), ...) are lowered to
// these same helpers with the test inverted, and ueq / one add a
// __unorddf2 call.
s16 __eqdf2(u64 a, u64 b) { return dne(a, b); }
s16 __nedf2(u64 a, u64 b) { return dne(a, b); }
s16 __ltdf2(u64 a, u64 b) { return dcmp(a, b, 1); }
s16 __ledf2(u64 a, u64 b) { return dcmp(a, b, 1); }
s16 __gtdf2(u64 a, u64 b) { return dcmp(a, b, -1); }
s16 __gedf2(u64 a, u64 b) { return dcmp(a, b, -1); }

// double <-> float conversions.
u64 __floatunsidf(u32 x);

// The subnormal float m * 2^-149, a normal double.
static COLD u64 dextendUnder(u64 sign, u32 m) {
    return m == 0 ? sign : sign | __muldf3(__floatunsidf(m), 0x36A0000000000000ULL);
}

u64 __extendsfdf2(u32 x) {
    u64 sign = ((u64)x & 0x80000000UL) << 32;
    s16 e = (s16)((x >> 23) & 0xFF);
    u32 m = x & 0x7FFFFFUL;
    if (e == 0) return dextendUnder(sign, m);
    if (e == 0xFF) {
        // Infinity, or a NaN quieted with its payload moved up to the
        // top of the wider mantissa (so a float NaN's payload survives a
        // round trip through double).
        u64 r = sign | DEXP_MASK | ((u64)m << 29);
        if (m != 0) r |= DQUIET_BIT;
        return r;
    }
    s16 unbiased = e - 127;
    return dpack(sign, unbiased, ((u64)m << 29) | DMANT_LEAD);
}

// The part of __truncdfsf2 that makes a subnormal float or zero: m has its
// leading 1 at bit 52, fexp is the biased float exponent, 0 or less.
static COLD u32 dtruncUnder(u32 sign, s16 fexp, u64 m) {
    if (fexp < -23) return sign;            // under half the smallest one
    s16 drop = 30 - fexp;
    u32 r = (u32)(m >> drop);
    u64 half = 1ULL << (drop - 1);
    u64 rest = m & (half + half - 1);
    if (rest > half || (rest == half && ((u16)r & 1))) r++;
    return sign | r;
}

u32 __truncdfsf2(u64 x) {
    u64 sign = (x & DSIGN_BIT) >> 32;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    u64 m = x & DMANT_MASK;
    if (e == 0) return (u32)sign;
    if (e == 0x7FF) {
        // A NaN whose payload lives only in the low 29 bits would lose it
        // all and become infinity; setting the quiet bit keeps it a NaN.
        if (m == 0) return (u32)sign | 0x7F800000UL;
        return (u32)sign | 0x7FC00000UL | (u32)(m >> 29);
    }
    s16 unbiased = e - DEXP_BIAS;
    s16 fexp = unbiased + 127;
    if (fexp >= 255) return (u32)sign | 0x7F800000UL;
    if (fexp <= 0) return dtruncUnder((u32)sign, fexp, m | DMANT_LEAD);
    // Round to nearest, ties to even, on the 29 bits that do not fit.  A
    // carry out of the mantissa steps the exponent, up to infinity.
    u32 r = ((u32)fexp << 23) | (u32)(m >> 29);
    u32 rest = (u32)m & 0x1FFFFFFFUL;
    if (rest > 0x10000000UL || (rest == 0x10000000UL && (r & 1))) r++;
    return (u32)sign | r;
}

// double <-> integer conversions.
u64 __floatunsidf(u32 x) {
    if (x == 0) return 0;
    s16 e = 31;
    while ((x & 0x80000000UL) == 0) { x <<= 1; e--; }
    return dpack(0, e, (u64)x << 21);   // bit 31 to bit 52
}


u64 __floatsidf(s32 x) {
    // Negate as unsigned: -LONG_MIN does not fit a signed long.
    if (x < 0) return __floatunsidf(0UL - (u32)x) | DSIGN_BIT;
    return __floatunsidf((u32)x);
}


u64 __floatundidf(u64 x) {
    if ((x >> 32) == 0) return __floatunsidf((u32)x);
    s16 e = 63;
    while ((x & DSIGN_BIT) == 0) { x <<= 1; e--; }
    // The leading 1 is at bit 63 and belongs at bit 52: round to nearest,
    // ties to even.  Added rather than ORed, it carries into the exponent.
    u16 rest = (u16)x & 0x7FF;
    x >>= 11;
    if (rest > 0x400 || (rest == 0x400 && ((u16)x & 1))) x++;
    return ((u64)(u16)(e + DEXP_BIAS - 1) << DEXP_SHIFT) + x;
}


u64 __floatdidf(s64 x) {
    if (x < 0) return __floatundidf(0ULL - (u64)x) | DSIGN_BIT;
    return __floatundidf((u64)x);
}


s32 __fixdfsi(u64 x) {
    u64 sign = x & DSIGN_BIT;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    if (e == 0) return 0;
    if (e == 0x7FF) {
        // NaN converts to 0; infinities saturate like overflow.
        if (x & DMANT_MASK) return 0;
        return sign ? (s32)0x80000000 : 0x7FFFFFFF;
    }
    s16 unbiased = e - DEXP_BIAS;
    if (unbiased < 0) return 0;
    if (unbiased > 30) return sign ? (s32)0x80000000 : 0x7FFFFFFF;
    u64 m = (x & DMANT_MASK) | DMANT_LEAD;
    s16 shift = 52 - unbiased;
    if (shift >= 0) m >>= shift; else m <<= -shift;
    return sign ? -(s32)m : (s32)m;
}


// __fixunsdfsi: unsigned double → uint32. Saturates to 0 for negative
// inputs and NaN, to 0xFFFFFFFF for inputs >= 2^32 and +inf. Used by clang
// when casting double values to unsigned integer types.
u32 __fixunsdfsi(u64 x) {
    if (x & DSIGN_BIT) return 0;                 // negative → 0
    u16 e = (u16)((x >> DEXP_SHIFT) & 0x7FF);
    if (e == 0) return 0;
    if (e == 0x7FF) return (x & DMANT_MASK) ? 0 : 0xFFFFFFFF;
    s16 unbiased = (s16)e - DEXP_BIAS;
    if (unbiased < 0) return 0;
    if (unbiased > 31) return 0xFFFFFFFF;
    u64 m = (x & DMANT_MASK) | DMANT_LEAD;
    if (unbiased >= 52) {
        m <<= (unbiased - 52);
    } else {
        m >>= (52 - unbiased);
    }
    return (u32)m;
}


// double to unsigned long long, saturating like __fixunsdfsi.
u64 __fixunsdfdi(u64 x) {
    if (x & DSIGN_BIT) return 0;
    s16 e = (s16)((x >> DEXP_SHIFT) & 0x7FF);
    if (e == 0x7FF && (x & DMANT_MASK)) return 0;    // NaN
    e -= DEXP_BIAS;
    if (e < 0) return 0;
    if (e > 63) return 0xFFFFFFFFFFFFFFFFULL;
    u64 m = (x & DMANT_MASK) | DMANT_LEAD;
    return e >= DEXP_SHIFT ? m << (e - DEXP_SHIFT) : m >> (DEXP_SHIFT - e);
}


// double to long long, saturating like __fixdfsi.
s64 __fixdfdi(u64 x) {
    u64 m = __fixunsdfdi(x & ~DSIGN_BIT);
    if (x & DSIGN_BIT) return m >> 63 ? (s64)DSIGN_BIT : -(s64)m;
    return m >> 63 ? 0x7FFFFFFFFFFFFFFFLL : (s64)m;
}
