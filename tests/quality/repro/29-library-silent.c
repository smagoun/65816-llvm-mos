/* rand() was seeded from the clock, printf cut a call off at 255 characters, malloc ended at 48 KB in all and
   32 KB at once, and calloc, realloc and free have to agree with it.
   Bare metal has too little memory for the last part. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char big[700];
static unsigned char *p[90];
int main(void) {
  int ok = rand() == 16838 && rand() == 5758, i, n; long k;
  for (i = 0; i < 599; i++) big[i] = 'a' + i % 26;
  n = printf("PASS if %s is followed by %%", big); printf(" 5: %d\n", n - 619);
  for (i = 0; i < 90; i++) { p[i] = malloc(2000 + i); if (p[i]) memset(p[i], i, 2000 + i); else ok = 0; }
  for (i = 0; i < 90; i++) for (n = 0; p[i] && n < 2000 + i; n += 97) if (p[i][n] != i) ok = 0;
  for (i = 0; i < 90; i += 2) free(p[i]);
  for (i = 0; i < 90; i += 2) if (!(p[i] = calloc(1000, 2)) || p[i][0] || p[i][1999]) ok = 0;
  for (i = 0; i < 90; i++) if (p[i] && (p[i][1500] != (i & 1 ? i : 0))) ok = 0;
  for (i = 0; i < 90; i++) free(p[i]);
  unsigned char *q = malloc(40000UL);
  if (!q) return printf("FAIL\n"), 1;
  memset(q, 7, 40000UL); q = realloc(q, 100000UL);
  if (!q) return printf("FAIL\n"), 1;
  memset(q + 40000UL, 9, 60000UL);
  for (k = 0; k < 100000UL; k += 611) if (q[k] != (k < 40000UL ? 7 : 9)) ok = 0;
  free(q);
  for (i = 0; i < 30; i++) { q = malloc(200000UL); if (!q) ok = 0; free(q); }
  void *volatile none = malloc(20000000UL); if (none) ok = 0;
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
