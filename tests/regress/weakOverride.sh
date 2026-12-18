#!/bin/bash
# link816: a strong function replaces another object's weak one for that
# object's own calls too, when nothing else refers to it.  Before, the
# dead-code pass kept the weak one and dropped the strong.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); T=$(mktemp -d)
C="$R/tools/llvm-mos-build/bin/clang --target=w65816 -O2 -ffunction-sections -c -x c -"
echo '__attribute__((weak, noinline)) int hook(int a) { return a + 1; } int lib(int a) { return hook(a); }' | $C -o $T/lib.o
echo 'int hook(int a) { return a + 0x5a5a; }' | $C -o $T/strong.o
echo 'extern int lib(int); int main(void) { return lib(1); } void __start(void) { main(); }' | $C -o $T/main.o
"$R/tools/link816" -o $T/a.bin --map $T/a.map $T/main.o $T/lib.o $T/strong.o > $T/log 2>&1 || { cat $T/log; exit 1; }
if xxd -p $T/a.bin | tr -d '\n' | grep -q 5a5a; then echo ok; else echo "FAILED: the weak hook was linked"; exit 1; fi
