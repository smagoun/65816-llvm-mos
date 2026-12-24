/* A precision of 0 prints the value 0 as no digits, except for the 0 that "#" gives an octal number. */
#include <stdio.h>
#include <string.h>
static int bad;
static void is(const char *want, const char *fmt, long v) { char s[40]; int n = sprintf(s, fmt, v);
  if (strcmp(s, want) || n != (int)strlen(want)) printf("%s: [%s] want [%s]\n", fmt, s, want), bad = 1; }
int main(void) {
  is("", "%.0ld", 0); is("", "%.lu", 0); is("", "%.0lx", 0); is("", "%#.0lX", 0); is("", "%.0lo", 0); is("0", "%#.0lo", 0);
  is("     ", "%5.0ld", 0); is("    |", "%-4.0ld|", 0); is("    ", "%04.0ld", 0); is("+", "%+.0ld", 0); is(" ", "% .0ld", 0);
  is("7", "%.0ld", 7); is("0", "%ld", 0); is("0", "%.1ld", 0); is("000", "%.3ld", 0); is("0", "%#lo", 0); is("017", "%#.0lo", 15);
  printf("%s\n", bad ? "FAIL" : "PASS"); return bad; }
