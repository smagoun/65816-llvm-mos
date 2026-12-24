/* What is written to a memory file is there when it is opened again. fprintf fills it to the last byte and adds no NUL. */
#include <stdio.h>
#include <string.h>
static char mem[10], s[40];
static const char *all(const char *name) { FILE *f = fopen(name, "r"); size_t n = f ? fread(s, 1, 39, f) : 0; s[n] = 0; if (f) fclose(f); return s; }
int main(void) { FILE *f, *g; volatile int one = 1; int n, ok = 1;
  mfsRegister("m", mem, 0, 10, 1);
  f = fopen("m", "w"); fputs("hello", f); fclose(f);
  if (strcmp(all("m"), "hello")) ok = 0, printf("reopen [%s]\n", s);
  f = fopen("m", "a"); fputc('!', f); fflush(f);
  if (strcmp(all("m"), "hello!")) ok = 0, printf("flush [%s]\n", s);
  n = fprintf(f, "%d%s", one, "234"); g = f; fclose(g);
  if (n != 4 || strcmp(all("m"), "hello!1234")) ok = 0, printf("fill %d [%s]\n", n, s);
  f = fopen("m", "r+"); fprintf(f, "%d", one); fclose(f);
  if (strcmp(all("m"), "1ello!1234")) ok = 0, printf("middle [%s]\n", s);
  f = fopen("m", "a"); n = fprintf(f, "%d", one); if (n >= 0) ok = 0, printf("full %d\n", n); fclose(f);
  f = fopen("m", "w"); fclose(f);
  if (strcmp(all("m"), "")) ok = 0, printf("truncate [%s]\n", s);
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
