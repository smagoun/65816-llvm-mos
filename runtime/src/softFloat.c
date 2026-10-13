// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// 32-bit IEEE 754 soft-float runtime for the W65816 backend.
//
// Implements the libcalls clang emits for float ops:
//   __addsf3, __subsf3, __mulsf3, __divsf3
//   __negsf2
//   __cmpsf2, __eqsf2, __nesf2, __ltsf2, __gtsf2, __lesf2, __gesf2
//   __floatsisf, __floatunsisf
//   __fixsfsi, __fixunssfsi
//
// All routines operate on the 32-bit IEEE representation cast through
// `unsigned long` so the compiler treats them as integers.  No actual
// float operators appear in the source, so no recursive __addsf3 etc.
// references are emitted; the only libcalls used are __mulsi3 (for
// multiplying mantissas) and shift helpers, which already exist in
// libgcc.s.
//
// Limitations (V1):
//   - No subnormal / denormal handling — values flush to zero.
//   - Round-to-zero (truncation) only; no banker's rounding.
//   - Add/sub use a 24-bit mantissa; underflow rounding is crude.
//
// NaN and infinity follow IEEE 754 (and compiler-rt, whose libcall
// contract LLVM lowers to): a NaN operand comes back quieted with its
// payload kept, an invalid operation (inf - inf, 0 * inf, 0 / 0,
// inf / inf) returns the default NaN, infinities add, multiply and divide
// as IEEE says, and every comparison with a NaN is unordered.  The checks
// hang off the class fpClass already computes, so ordinary operands pay
// one branch.  Float to integer saturates: NaN converts to 0, +inf and
// too-large values to the type's maximum, -inf and too-negative values to
// its minimum (0 for unsigned).

typedef unsigned long u32;
typedef long          s32;
typedef unsigned int  u16;
typedef int           s16;

// IEEE 754 single bit fields.
#define SIGN_BIT   0x80000000UL
#define EXP_MASK   0x7F800000UL
#define EXP_SHIFT  23
#define EXP_BIAS   127
#define MANT_MASK  0x007FFFFFUL
#define MANT_LEAD  0x00800000UL  // implicit leading 1
#define QUIET_BIT  0x00400000UL  // mantissa MSB: set = quiet NaN
#define DEFAULT_NAN 0x7FC00000UL // what an invalid operation returns
#define FPC_ZERO   0             // fpClass results
#define FPC_NORMAL 1
#define FPC_INF    2
#define FPC_NAN    3
#define FPC_SPECIAL 2            // set in the class of an inf or NaN only
// The special-value paths are kept out of line: inlined, they grew the
// hot functions' frames and the compiler speculated their tests into the
// normal path.
#define COLD __attribute__((noinline))

COLD s16 __unordsf2(u32 a, u32 b);

static u16 fpClass(u32 x, u32 *out_sign, s16 *out_exp, u32 *out_mant) {
    *out_sign = x & SIGN_BIT;
    s16 e = (s16)((x >> EXP_SHIFT) & 0xFF);
    u32 m = x & MANT_MASK;
    if (e == 0) {
        // Zero or subnormal — treat as zero (flush).
        *out_exp = 0;
        *out_mant = 0;
        return FPC_ZERO;
    }
    if (e == 0xFF) {
        // Inf or NaN — return as-is, caller decides.
        *out_exp = 0xFF;
        *out_mant = m;
        return (m == 0) ? FPC_INF : FPC_NAN;
    }
    // Normal — restore implicit leading 1.
    *out_exp = e - EXP_BIAS;
    *out_mant = m | MANT_LEAD;
    return FPC_NORMAL;
}

// a op b when an operand is a zero, an infinity or a NaN, apart from the
// zero cases the hot routines answer themselves (op: SP_ADD / SP_MUL /
// SP_DIV).  One out-of-line routine for all three keeps the rarely used
// code small, and it reclassifies the operands itself so the call sites
// stay small (see softDouble.c's dpSpecial).
#define SP_ADD 0
#define SP_MUL 1
#define SP_DIV 2
static COLD u32 fpSpecial(u16 op, u32 a, u32 b) {
    u32 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = fpClass(a, &sa, &ea, &ma);
    u16 cb = fpClass(b, &sb, &eb, &mb);
    // The first NaN operand wins, quieted; keeping its payload lets a
    // NaN's origin survive arithmetic.
    if (ca == FPC_NAN) return a | QUIET_BIT;
    if (cb == FPC_NAN) return b | QUIET_BIT;
    u32 sign = (a ^ b) & SIGN_BIT;
    if (op == SP_ADD) {
        // Opposite infinities cancel to nothing representable: invalid.
        if (ca == FPC_INF) return (cb == FPC_INF && sign) ? DEFAULT_NAN : a;
        if (cb == FPC_INF) return b;
        // 0 + 0 is -0 only when both are -0 (round to nearest).
        if (ca == FPC_ZERO) return (cb == FPC_ZERO) ? (a & b & SIGN_BIT) : b;
        return a;  // x + 0
    }
    if (op == SP_MUL) {
        // 0 * inf has no meaningful magnitude: invalid.
        if (ca == FPC_INF || cb == FPC_INF) {
            return (ca == FPC_ZERO || cb == FPC_ZERO) ? DEFAULT_NAN : (sign | EXP_MASK);
        }
        return sign;  // a zero operand
    }
    if (ca == FPC_INF) return (cb == FPC_INF) ? DEFAULT_NAN : (sign | EXP_MASK);
    if (cb == FPC_INF) return sign;  // finite / inf = signed zero
    // x / 0 is a signed infinity, but 0 / 0 is invalid.
    if (cb == FPC_ZERO) return (ca == FPC_ZERO) ? DEFAULT_NAN : (sign | EXP_MASK);
    return sign;  // 0 / x
}

static u32 fpPack(u32 sign, s16 exp, u32 mant) {
    if (mant == 0) return sign;  // zero
    // Normalize: shift mantissa until bit 23 is the leading 1.
    while ((mant & MANT_LEAD) == 0 && (mant & 0xFF800000UL) == 0) {
        mant <<= 1;
        exp--;
    }
    while (mant & 0xFF000000UL) {
        mant >>= 1;
        exp++;
    }
    s16 biased = exp + EXP_BIAS;
    if (biased <= 0) return sign;          // underflow -> 0
    if (biased >= 0xFF) return sign | EXP_MASK;  // overflow -> +/-inf
    return sign | ((u32)biased << EXP_SHIFT) | (mant & MANT_MASK);
}

u32 __addsf3(u32 a, u32 b) {
    u32 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = fpClass(a, &sa, &ea, &ma);
    u16 cb = fpClass(b, &sb, &eb, &mb);
    // x + 0 and 0 + x stay fast; every other zero, infinity or NaN case
    // goes out of line.
    if (ca == FPC_ZERO) return (cb == FPC_NORMAL) ? b : fpSpecial(SP_ADD, a, b);
    if (cb == FPC_ZERO) return (ca == FPC_NORMAL) ? a : fpSpecial(SP_ADD, a, b);
    if (__builtin_expect((ca | cb) & FPC_SPECIAL, 0)) return fpSpecial(SP_ADD, a, b);

    // Align: shift smaller-exp mantissa right.
    if (ea > eb) {
        s16 d = ea - eb;
        if (d > 25) return a;  // b becomes negligible
        mb >>= d;
        eb = ea;
    } else if (eb > ea) {
        s16 d = eb - ea;
        if (d > 25) return b;
        ma >>= d;
        ea = eb;
    }

    // Combine, respecting signs.
    if (sa == sb) {
        u32 m = ma + mb;
        return fpPack(sa, ea, m);
    } else {
        // Different signs -- subtract the smaller magnitude.  Exact
        // cancellation is +0 whichever operand was negative.
        if (ma > mb) {
            return fpPack(sa, ea, ma - mb);
        }
        if (mb > ma) {
            return fpPack(sb, eb, mb - ma);
        }
        return 0;
    }
}

u32 __subsf3(u32 a, u32 b) {
    return __addsf3(a, b ^ SIGN_BIT);
}

u32 __negsf2(u32 a) {
    return a ^ SIGN_BIT;
}

u32 __mulsf3(u32 a, u32 b) {
    u32 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = fpClass(a, &sa, &ea, &ma);
    u16 cb = fpClass(b, &sb, &eb, &mb);
    u32 sign = sa ^ sb;
    // x * 0 and 0 * x stay fast; every other zero, infinity or NaN case
    // goes out of line.  (This spelling measured faster than softDouble.c's
    // for this routine: the difference is register allocation, not work.)
    if (ca == FPC_ZERO || cb == FPC_ZERO) {
        return ((ca | cb) & FPC_SPECIAL) ? fpSpecial(SP_MUL, a, b) : sign;
    }
    if (__builtin_expect((ca | cb) & FPC_SPECIAL, 0)) return fpSpecial(SP_MUL, a, b);

    // 24-bit x 24-bit -> 48-bit product.  Take top 24 bits.
    // We approximate by multiplying the 16-bit halves and combining.
    u32 a_lo = ma & 0xFFFFUL;
    u32 a_hi = ma >> 16;        // 0..0xFF (8 bits significant)
    u32 b_lo = mb & 0xFFFFUL;
    u32 b_hi = mb >> 16;
    // p = a_lo*b_lo + (a_lo*b_hi + a_hi*b_lo)<<16 + a_hi*b_hi<<32
    u32 p_ll = a_lo * b_lo;     // 0..0xFFFE0001 (32 bits)
    u32 p_lh = a_lo * b_hi;     // 0..0xFE0001FF (24 bits ~)
    u32 p_hl = a_hi * b_lo;
    u32 p_hh = a_hi * b_hi;     // small
    // Top 32 bits of 48-bit product:
    //   (p_hh << 16) + p_lh + p_hl + (p_ll >> 16) + carries
    u32 mid = p_lh + p_hl;      // may overflow — track
    u32 carry_mid = (mid < p_lh) ? 0x10000UL : 0;
    u32 top = (p_hh << 16) + carry_mid + (mid >> 16) + (p_ll >> 16);
    // top is the upper 32 bits of the 48-bit product.  Bit 23 of the
    // INPUT mantissa is the leading 1, so the product's leading 1 is
    // at bit 47 (or 46 if both inputs have leading 1).  For two
    // normalised inputs, product is in [2^46, 2^48).  The top 32-bit
    // word (bits 16..47) holds the mantissa we want; we just need the
    // upper 24 bits as our output mantissa.
    s16 new_exp = ea + eb;
    if (top & 0x80000000UL) {
        // bit 47 set -> shift right to put bit 46 at 23
        top >>= 8;  // bring bit 47 to bit 39, then bit 39 to 31, then ...
        // Want the mantissa at bits 23..0 (24 bits with leading 1 at 23).
        // We have top 32 bits of 48-bit product; bit 47 = bit 31 of `top`.
        // After (top >> 8), bit 47 is at bit 23 — exactly where we want it.
        new_exp += 1;
    } else {
        // bit 46 set -> shift right by 7 to get bit 46 at 23
        top >>= 7;
    }
    return fpPack(sign, new_exp, top & 0xFFFFFFUL);
}

u32 __divsf3(u32 a, u32 b) {
    u32 sa, sb, ma, mb;
    s16 ea, eb;
    u16 ca = fpClass(a, &sa, &ea, &ma);
    u16 cb = fpClass(b, &sb, &eb, &mb);
    u32 sign = sa ^ sb;
    // 0 / x stays fast; every other zero, infinity or NaN case goes out of
    // line.
    if (ca == FPC_ZERO && cb == FPC_NORMAL) return sign;
    if (__builtin_expect(ca != FPC_NORMAL || cb != FPC_NORMAL, 0)) return fpSpecial(SP_DIV, a, b);

    // Long division: quotient = ma/mb, in 24+1 bits.  We shift ma left
    // until larger than mb, accumulating quotient bits.  Use a 32-bit
    // numerator (ma starts at bit 23, gets up to bit 30 after shifts).
    u32 q = 0;
    u32 num = ma;
    for (s16 i = 0; i < 24; i++) {
        q <<= 1;
        if (num >= mb) {
            num -= mb;
            q |= 1;
        }
        num <<= 1;
    }
    // q has 24 bits.  Result exponent: ea - eb.  Then normalize.
    s16 new_exp = ea - eb;
    return fpPack(sign, new_exp, q);
}

// Order of a against b: -1, 0 or 1.  Neither may be a NaN.  Kept free of
// calls: one would push its values into callee-saved slots and, on this
// target, stop the stack-slot promotion for the whole function.
// Infinities need no case of their own: their bit patterns are the
// largest magnitudes.
static s16 forder(u32 a, u32 b) {
    if (a == b) return 0;
    u32 sa = a & SIGN_BIT;
    u32 sb = b & SIGN_BIT;
    if (sa != sb) {
        // Different signs.  Negative is less, except both zeros.
        if ((a | b) << 1 == 0) return 0;  // +0 == -0
        return sa ? -1 : 1;
    }
    // Same sign.  Magnitude compare; if both negative, swap result.
    u32 am = a & 0x7FFFFFFFUL;
    u32 bm = b & 0x7FFFFFFFUL;
    s16 r = (am < bm) ? -1 : 1;
    return sa ? -r : r;
}

// 1 when a or b might be a NaN: only an all-ones exponent can be one.
// With the sign forced on, a high word of 0xFF80 or more has all exponent
// bits set.  Spelled as a 16-bit compare because the equivalent mask test
// is widened by the optimizer into a 32-bit one, several times dearer.
static u16 fmaybeNan(u32 a, u32 b) {
    return ((u16)(a >> 16) | 0x8000) >= 0xFF80 ||
           ((u16)(b >> 16) | 0x8000) >= 0xFF80;
}

// The comparison when an operand has an all-ones exponent: `unord` for a
// NaN, else the ordinary order (infinities).
static COLD s16 fcmpSpecial(u32 a, u32 b, s16 unord) {
    return __unordsf2(a, b) ? unord : forder(a, b);
}

// compiler-rt's contract, which LLVM's soft-float lowering assumes: the
// helpers tested with `< 0` / `<= 0` / `== 0` / `!= 0` (lt, le, eq, ne,
// cmp) answer 1 for unordered, the ones tested with `> 0` / `>= 0` (gt,
// ge) answer -1, so every ordered predicate is false on a NaN and its
// negation (!(a < b) is __ltsf2 >= 0) true.
s16 __cmpsf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, 1) : forder(a, b);
}
s16 __eqsf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, 1) : forder(a, b);
}
s16 __nesf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, 1) : forder(a, b);
}
s16 __ltsf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, 1) : forder(a, b);
}
s16 __lesf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, 1) : forder(a, b);
}
s16 __gtsf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, -1) : forder(a, b);
}
s16 __gesf2(u32 a, u32 b) {
    return fmaybeNan(a, b) ? fcmpSpecial(a, b, -1) : forder(a, b);
}

// __unordsf2: 1 if either arg is NaN, else 0. Used for IEEE 754
// unordered comparisons (a < b is false if either is NaN, etc.).
s16 __unordsf2(u32 a, u32 b) {
    u32 ax = a & 0x7FFFFFFFUL;
    u32 bx = b & 0x7FFFFFFFUL;
    // NaN: exp=0xFF, mantissa != 0  →  ax > 0x7F800000
    return (ax > 0x7F800000UL) || (bx > 0x7F800000UL) ? 1 : 0;
}

u32 __floatsisf(s32 i) {
    if (i == 0) return 0;
    u32 sign = 0;
    u32 v;
    if (i < 0) {
        sign = SIGN_BIT;
        v = (u32)(-i);
    } else {
        v = (u32)i;
    }
    // Find leading 1 position (1..31).
    s16 lead = 31;
    while ((v & 0x80000000UL) == 0) { v <<= 1; lead--; }
    // After this loop, leading 1 is at bit 31.  We want it at bit 23
    // for IEEE mantissa (with implicit lead bit chopped at pack time).
    // Mantissa = top 24 bits of v.
    u32 mant = v >> 8;
    s16 exp = lead;
    return fpPack(sign, exp, mant);
}

u32 __floatunsisf(u32 v) {
    if (v == 0) return 0;
    s16 lead = 31;
    u32 t = v;
    while ((t & 0x80000000UL) == 0) { t <<= 1; lead--; }
    u32 mant = t >> 8;
    s16 exp = lead;
    return fpPack(0, exp, mant);
}

s32 __fixsfsi(u32 a) {
    u32 sa, ma;
    s16 ea;
    u16 ca = fpClass(a, &sa, &ea, &ma);
    if (ca != FPC_NORMAL) {
        // Zero and NaN convert to 0; infinities saturate like overflow.
        if (ca != FPC_INF) return 0;
        return sa ? -2147483647L - 1 : 2147483647L;
    }
    if (ea < 0) return 0;          // |a| < 1
    if (ea >= 31) {                // overflow
        return sa ? -2147483647L - 1 : 2147483647L;
    }
    // Mantissa has leading 1 at bit 23.  Shift to put leading 1 at bit ea.
    u32 v;
    if (ea >= 23) v = ma << (ea - 23);
    else          v = ma >> (23 - ea);
    return sa ? -(s32)v : (s32)v;
}

u32 __fixunssfsi(u32 a) {
    u32 sa, ma;
    s16 ea;
    u16 ca = fpClass(a, &sa, &ea, &ma);
    if (ca != FPC_NORMAL) {
        // Zero, NaN and -inf convert to 0; +inf saturates.
        return (ca == FPC_INF && sa == 0) ? 0xFFFFFFFFUL : 0;
    }
    if (sa) return 0;              // negative -> 0
    if (ea < 0) return 0;
    if (ea >= 32) return 0xFFFFFFFFUL;
    if (ea >= 23) return ma << (ea - 23);
    return ma >> (23 - ea);
}
