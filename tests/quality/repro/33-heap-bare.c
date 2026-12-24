/* malloc without a Memory Manager has one window, and must say NULL when it is full, not call the toolbox.
   With one it goes on; either way the blocks are distinct and usable again. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char *p[60];
int main(void) { int i, k, n = 0, ok = 1;
  void *volatile big = malloc(300000UL); if (big) memset(big, 1, 300000UL); free(big);
  for (i = 0; i < 60; i++) if ((p[i] = malloc(1500)) != 0) memset(p[i], i, 1500), n++; else break;
  for (i = 0; i < n; i++) for (k = 0; k < 1500; k += 13) if (p[i][k] != i) ok = 0;
  for (i = 0; i < n; i++) free(p[i]);
  for (i = 0; i < n; i++) if (!(p[i] = malloc(1500))) ok = 0;
  if (n < 3) ok = 0;
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
