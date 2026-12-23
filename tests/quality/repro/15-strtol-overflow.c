/* strtol must clamp to LONG_MAX. */
#include <stdio.h>
#include <stdlib.h>
int main(void) { long v = strtol("99999999999", 0, 10); int ok = v == 2147483647L; printf("%s strtol=%ld want 2147483647\n", ok ? "PASS" : "FAIL", v); return !ok; }
