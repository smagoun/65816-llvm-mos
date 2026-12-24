/* sqrt, cbrt, pow, exp and log at the small end of double: they flushed subnormals to zero, and cbrt(1e-200) was
   infinite. */
#include <stdio.h>
#include <math.h>
static volatile double t = 4.9406564584124654e-324, z = 5e-309;
static int near(double a, double b) { return fabs(a / b - 1) < 1e-6; }
int main(void) { int ok = 1;
#define C(x) do { if (!(x)) ok = 0, printf("line %d ", __LINE__); } while (0)
  C(sqrt(0.25 + t) == 0.5 && sqrt(1e-10 + t) == 1e-5); C(sqrt(t) == 2.2227587494850775e-162); C(near(cbrt(1e-200), 2.15443469e-67)); C(near(cbrt(-8), -2)); C(near(cbrt(z), 1.70997595e-103));
  C(pow(2, -1074) == t); C(near(exp(-740), 4.199558e-322 ) || fabs(exp(-740) - 4.2e-322) < 1e-323); C(near(log(t), -744.44007192));
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
