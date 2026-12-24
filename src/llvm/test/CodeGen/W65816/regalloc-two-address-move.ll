; Compiles at all.  The two-address pass moved the copy of a call argument to A
; above a subtraction, which needs A too: "ran out of registers during register
; allocation", whatever the allocator.
; See patches/0011-regalloc-single-register-class.patch.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 -regalloc=basic < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

; CHECK-LABEL: f:
; CHECK:       jsl	__mulsi3
; CHECK:       jsl	__mulsi3
; CHECK:       rtl
define void @f(ptr noundef writeonly captures(none) initializes((0, 8)) %r, ptr noundef readonly captures(none) %a, ptr noundef readonly captures(none) %b) {
entry:
  %0 = load <2 x i32>, ptr %a, align 8
  %1 = load <2 x i32>, ptr %b, align 8
  %sub = sub <2 x i32> %0, %1
  %mul = mul <2 x i32> %sub, %0
  store <2 x i32> %mul, ptr %r, align 8
  ret void
}
