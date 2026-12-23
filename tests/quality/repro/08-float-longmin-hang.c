/* (float)LONG_MIN never returns: __floatsisf negates LONG_MIN as a signed long. */
#include <stdio.h>
#include <limits.h>
volatile long l = LONG_MIN;
int main(void) { float f = (float)l; int ok = f == -2147483648.0f; printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
