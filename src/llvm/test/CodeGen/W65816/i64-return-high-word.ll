; DPF0, the high word of an i64 return value, is direct-page slot $F0, and the
; coalescer may put any register at the other end of its COPY.  Only A was
; handled: `(hi << 32) | lo` and `x << 48` crashed the compiler with
; "copyPhysReg unhandled: src=IMG0 dst=DPF0".
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

; CHECK-LABEL: join:
; CHECK:       lda	0xd0
; CHECK-NEXT:  sta	0xf0
; CHECK:       rtl
define i64 @join(i32 %hi, i32 %lo) {
  %h = zext i32 %hi to i64
  %s = shl i64 %h, 32
  %l = zext i32 %lo to i64
  %r = or i64 %s, %l
  ret i64 %r
}

; CHECK-LABEL: shl48:
; CHECK:       sta	0xf0
; CHECK:       rtl
define i64 @shl48(i64 %x) {
  %r = shl i64 %x, 48
  ret i64 %r
}
