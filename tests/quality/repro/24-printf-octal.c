/* %llo of a large value wrote past printf's digit buffer, and %8.2f ignored the width. */
#include <stdio.h>
#include <string.h>
int main(void) { char a[40], b[40]; sprintf(a, "%#llo", ~0ULL); sprintf(b, "%8.2f|%-8.1f|", 3.14159, 2.5);
  int ok = !strcmp(a, "01777777777777777777777") && !strcmp(b, "    3.14|2.5     |"); printf("%s %s %s\n", ok ? "PASS" : "FAIL", a, b); return !ok; }
