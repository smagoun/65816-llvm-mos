; Frame lowering never aligns S, so a local that asks for more than the 2
; bytes any type has is given room to spare and its address rounded up.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O0 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

declare void @use(ptr)

; CHECK-LABEL: aligned16:
; CHECK:       and	#0xfff0
; CHECK:       jsl	use
define void @aligned16() {
  %a = alloca [16 x i8], align 16
  call void @use(ptr %a)
  ret void
}

; CHECK-LABEL: aligned2:
; CHECK-NOT:   and
; CHECK:       jsl	use
define void @aligned2() {
  %a = alloca [16 x i8], align 2
  call void @use(ptr %a)
  ret void
}

; CHECK-LABEL: dynamic16:
; CHECK:       and	#0xfff0
; CHECK:       jsl	use
define void @dynamic16(i16 %n) {
  %a = alloca i8, i16 %n, align 16
  call void @use(ptr %a)
  ret void
}
