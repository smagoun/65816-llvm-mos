; A struct passed by value travels as the address of a copy (`byval`), and the
; caller makes the copy: passing the original's address let the callee change
; the caller's struct.  A struct aligned past 2 gets an aligned copy.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

%big = type { [40 x i16] }
declare void @take(ptr byval(%big) align 2)
declare void @take16(ptr byval(%big) align 16)

; CHECK-LABEL: pass:
; CHECK:       jsl	memcpy
; CHECK:       tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc	#
; CHECK:       jsl	take{{$}}
define void @pass(ptr %p) {
  call void @take(ptr byval(%big) align 2 %p)
  ret void
}

; CHECK-LABEL: passAligned:
; CHECK:       and	#0xfff0
; CHECK:       jsl	memcpy
; CHECK:       jsl	take16
define void @passAligned(ptr %p) {
  call void @take16(ptr byval(%big) align 16 %p)
  ret void
}
