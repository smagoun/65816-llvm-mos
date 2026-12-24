/* fscanf must leave what it did not use for the next read: it took a whole line, up to 255 characters, each time. */
#include <stdio.h>
#include <string.h>
static char mem[900];
int main(void) { FILE *f; int i, v, sum = 0, n = 0, a = 0, b = 0, ok = 1; long at = 0; char w[20], c = 0;
  mfsRegister("in", mem, 0, 900, 1);
  if (!(f = fopen("in", "w+"))) { printf("FAIL open\n"); return 1; }
  for (i = 0; i < 120; i++) fprintf(f, "%d ", i);
  fprintf(f, "\n12ab -7,0x1Fz word:rest\n0xg 5");
  rewind(f);
  while (n < 120 && fscanf(f, "%d", &v) == 1) { sum += v; n++; }
  if (n != 120 || sum != 7140) ok = 0, printf("list %d %d\n", n, sum);
  if (fscanf(f, "%d", &a) != 1 || a != 12 || fgetc(f) != 'a') ok = 0, printf("number\n");
  if (fscanf(f, "%d", &a) != 0 || fgetc(f) != 'b') ok = 0, printf("mismatch\n");
  at = ftell(f); if (fscanf(f, "%d", &a) != 1 || ftell(f) != at + 3 || fseek(f, -2, SEEK_CUR) || fgetc(f) != '-') ok = 0, printf("position\n");
  fseek(f, at, SEEK_SET);
  if (fscanf(f, "%d,%i%c%n", &a, &b, &c, &v) != 3 || a != -7 || b != 31 || c != 'z' || v != 9) ok = 0, printf("mixed %d %d %d %d\n", a, b, c, v);
  if (fscanf(f, " %[^:]", w) != 1 || strcmp(w, "word") || fgetc(f) != ':') ok = 0, printf("set\n");
  if (fscanf(f, "%2s", w) != 1 || strcmp(w, "re") || (at = ftell(f), fgetc(f)) != 's' || mem[at] != 's') ok = 0, printf("width\n");
  if (fscanf(f, "%s", w) != 1 || strcmp(w, "t")) ok = 0, printf("word\n");
  if (fscanf(f, "%x", &a) != 0 || fgetc(f) != 'g') ok = 0, printf("0x\n");
  if (fscanf(f, "%d%d", &a, &b) != 1 || a != 5 || !feof(f)) ok = 0, printf("end\n");
  if (fscanf(f, "%d", &a) != EOF) ok = 0, printf("past end\n");
  if (sscanf("0x1f 017 9", "%i %i %i", &a, &b, &v) != 3 || a != 31 || b != 15 || v != 9) ok = 0, printf("bases\n");
  if (sscanf("0", "%x", &a) != 1 || a || sscanf("0x5", "%1x%c", &a, &c) != 2 || a || c != 'x') ok = 0, printf("zero\n");
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
