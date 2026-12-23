; Two values for one register: the asm would silently see only one of them.
;
; RUN: not llc -mtriple=w65816 -O0 < %s 2>&1 | FileCheck %s
; RUN: not llc -mtriple=w65816 -O2 < %s 2>&1 | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

; CHECK: error: two different operands in the same register
; CHECK-NOT: error
define i16 @f(i16 %x, i16 %y) {
  %r = call i16 asm sideeffect "nop", "={a},{a},{a}"(i16 %x, i16 %y)
  ret i16 %r
}

define i16 @g(i16 %x) {
  %r = call i16 asm sideeffect "nop", "={a},{a},{a}"(i16 %x, i16 %x)
  ret i16 %r
}
