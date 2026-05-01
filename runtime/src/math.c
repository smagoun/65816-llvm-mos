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
        // |x| < 1: floor(positive) = 0, floor(negative) = -1.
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


float floorf(float x) {
    return (float)floor((double)x);
}


float ceilf(float x) {
    return (float)ceil((double)x);
}


// fmod(x, y) = x - trunc(x / y) * y.  trunc(q) = round-toward-zero.
double fmod(double x, double y) {
    if (y == 0.0) {
        return 0.0;  // implementation-defined; we return 0
    }
    double q = x / y;
    // trunc: floor for positives, ceil for negatives.
    double t;
    if (q < 0.0) {
        t = -floor(-q);
    } else {
        t = floor(q);
    }
    return x - t * y;
}


float fmodf(float x, float y) {
    return (float)fmod((double)x, (double)y);
}
