/* scanf reads floating numbers with strtod's exact rounding, one character at a time: it cannot back up over "1e+".
   (lib.py checks many more at random.) */
#include <stdio.h>
#include <string.h>
static char in[] = "1.5 -2.5e3,0x1.8p1 inf 1e+x 7";
int main(void) { double d = 0, e = 0, h = 0, i = 0; float f = 0, g = 0; long double l = 0; int n = 0, c = 0, ok = 1; FILE *s;
  mfsRegister("in", in, strlen(in), strlen(in), 0); s = fopen("in", "r");
  if (fscanf(s, "%f %lf,%la%lg", &f, &d, &h, &i) != 4 || f != 1.5f || d != -2500 || h != 3 || i != __builtin_inf()) ok = 0, puts("file");
  if (fscanf(s, "%lf", &e) != 0 || e != 0 || fgetc(s) != 'x' || fscanf(s, "%d", &c) != 1 || c != 7) ok = 0, puts("mismatch");
  if (sscanf(" 12.345678 .5", "%4f%n%*f%Lf", &g, &n, &l) != 2 || g != 12.3f || n != 5 || l != 0.5L) ok = 0, puts("width");
  if (sscanf("0.1 1e400 1e-400", "%lE%lG%lf", &d, &e, &h) != 3 || d != 0.1 || e != __builtin_inf() || h != 0) ok = 0, puts("range");
  if (sscanf("9007199254740993", "%lf", &d) != 1 || d != 9007199254740992.0 || sscanf("16777217", "%f", &f) != 1 || f != 16777216.0f) ok = 0, puts("rounding");
  if (sscanf("", "%f", &f) != EOF || sscanf("x", "%f", &f) != 0) ok = 0, puts("nothing");
  puts(ok ? "PASS" : "FAIL"); return !ok; }
