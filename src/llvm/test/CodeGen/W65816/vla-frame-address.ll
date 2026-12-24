; After an alloca S is no longer the frame's base, so the address of a fixed
; local comes from the $F6 frame pointer, not from TSC; and leaving a VLA's
; scope (llvm.stackrestore) sets S back.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

declare void @use(ptr, ptr)
declare ptr @llvm.stacksave.p0()
declare void @llvm.stackrestore.p0(ptr)

; CHECK-LABEL: f:
; CHECK:       tsc
; CHECK-NEXT:  sta	0xf4
; CHECK:       sbc	0xe0
; CHECK-NEXT:  dec a
; CHECK-NEXT:  ora	#0x1
; CHECK-NEXT:  tcs
; CHECK-NOT:   tsc
; CHECK:       lda	0xf6
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc	#
; CHECK:       jsl	use
; CHECK:       lda	0xf4
; CHECK:       tcs
; CHECK:       tcs
; CHECK:       rtl
define void @f(i16 %n) {
  %fixed = alloca [10 x i8], align 1
  %sp = call ptr @llvm.stacksave.p0()
  %vla = alloca i8, i16 %n, align 1
  call void @use(ptr %vla, ptr %fixed)
  call void @llvm.stackrestore.p0(ptr %sp)
  ret void
}
