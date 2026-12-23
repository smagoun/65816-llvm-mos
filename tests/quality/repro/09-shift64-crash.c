/* O1+: compiler crash, "copyPhysReg unhandled: src=IMG0 dst=DPF0". */
#include <stdio.h>
__attribute__((noinline)) unsigned long long join(unsigned long hi, unsigned long lo) { return ((unsigned long long)hi << 32) | lo; }
int main(void) { unsigned long long v = join(0x1234, 0x5678); int ok = (unsigned long)(v >> 32) == 0x1234 && (unsigned long)v == 0x5678; printf("%s\n", ok ? "PASS" : "FAIL"); return !ok; }
