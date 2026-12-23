/* O1+: machine-latecleanup deletes the `lda #0` that sets Z for the branch (LDAi16imm lacks Defs=[P]). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const float zero[1] = {0.0f};
__attribute__((noreturn, noinline)) void fail(void) { printf("FAIL 0.0f != 0.0f\n"); exit(1); }
__attribute__((noinline)) void check(void) { float r; int i; for (i = 0; i < 1; i++) { r = __builtin_copysignf(-0.0f, 2.0f); if (memcmp(&r, &zero[i], 4) != 0) fail(); } }
int main(void) { check(); printf("PASS\n"); return 0; }
