/* "ran out of registers during register allocation": an argument for a call was put in A too early (mul), and a long
   live range was taken for one that cannot be spilled (digits). */
#include <stdio.h>
#include <string.h>
#define N __attribute__((noinline))
typedef unsigned long V __attribute__((vector_size(8)));
N void mul(V *r, V *a, V *b) { *r = (*a - *b) * *a; }
N char *digits(char *buffer, unsigned long long value, char type) {
  int base, i = 30;
  buffer[31] = 0;
  switch (type) {
  case 'u': case 'o': case 'x': case 'X':
    if (type == 'u') base = 10; else base = 16;
    while (i >= 0) {
      if (type == 'X') buffer[i--] = "0123456789ABCDEF"[value % base];
      else buffer[i--] = "0123456789abcdef"[value % base];
      if ((value = value / base) == 0) break;
    }
  }
  return &buffer[++i]; }
int main(void) {
  V a = {100000, 7}, b = {1, 9}, r; char s[32]; int ok;
  mul(&r, &a, &b); ok = r[0] == 1409965408UL && r[1] == 4294967282UL;
  ok = ok && !strcmp(digits(s, 12345678901234567890ULL, 'u'), "12345678901234567890");
  ok = ok && !strcmp(digits(s, 0xfedcba9876543210ULL, 'x'), "fedcba9876543210") && !strcmp(digits(s, 0xABC, 'X'), "ABC");
  printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
