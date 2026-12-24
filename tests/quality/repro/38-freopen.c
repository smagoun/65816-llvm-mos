/* freopen points stdin and stdout at files, for printf and getchar too; closing them brings the console back.
   putc and getc are functions as well as macros. */
#include <stdio.h>
#include <string.h>
#include <time.h>
static char in[40] = "42 seven\nx", out[80];
int main(void) { int v = 0, c, d, e, ok = 1; char w[10] = ""; FILE *f; int (*put)(int, FILE *) = putc; int (*get)(FILE *) = getc;
  mfsRegister("in", in, 10, 40, 0); mfsRegister("out", out, 0, 80, 1);
  if (freopen("in", "r", stdin) != stdin || freopen("out", "w", stdout) != stdout) return 1;
  int n = scanf("%d %s", &v, w); c = getchar(); d = get(stdin); e = getchar();
  printf("%d %s", v, w); putchar('-'); puts("line"); fputs("s", stdout); put('p', stdout); fprintf(stdout, "%c", 'f');
  fclose(stdout); fclose(stdin);
  if (n != 2 || v != 42 || strcmp(w, "seven") || c != '\n' || d != 'x' || e != EOF) ok = 0, printf("in %d %d %s %d %d %d\n", n, v, w, c, d, e);
  if (strcmp(out, "42 seven-line\nspf")) ok = 0, printf("out [%s]\n", out);
  f = fopen("in", "r"); if (freopen("out", "r", f) != f || fgetc(f) != '4') ok = 0, printf("other\n"); fclose(f);
  if (freopen("none", "r", stdout)) ok = 0, printf("missing\n");
  if (difftime(100, 40) != 60.0) ok = 0, printf("difftime\n");
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
