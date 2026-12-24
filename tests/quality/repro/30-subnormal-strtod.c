/* float and double arithmetic flushed subnormals to zero, 1 / subnormal was a NaN pattern, and strtod was not exact.
   tests/quality/lib.py checks both at length. */
#include <stdio.h>
#include <stdlib.h>
static volatile double t = 4.9406564584124654e-324, m = 2.2250738585072014e-308, z = 5e-309; static volatile float f = 1e-40f;
int main(void) { int ok = 1; volatile double d;
#define C(x) do { if (!(x)) ok = 0, printf("line %d ", __LINE__); } while (0)
  C(t > 0 && t + t == 2 * t && t / 2 == 0 && m - t < m && m / 2 == 1.1125369292536007e-308); C(1 / z == 2e308 / 1.0 || 1 / z > 1.7e308);
  C(f > 0 && f * 2 == f + f && f * 2 > f && (float)((double)f) == f && (float)1e-46 == 0); C((double)f == 9.99994610111476009e-41);
  d = strtod("0.1", 0); C(d == 0.1); C(strtod("1.7976931348623157e308", 0) == 1.7976931348623157e308); C(strtod("4.9e-324x", 0) == t);
  C(strtod("0x1.8p-1074", 0) == 2 * t); C(strtof("16777217", 0) == 16777216.0f); C(strtof("16777217.0000000000000000000001", 0) == 16777218.0f);
  C(strtod("-infinity", 0) < -1e308); d = strtod("nan(1)", 0); C(d != d);
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
