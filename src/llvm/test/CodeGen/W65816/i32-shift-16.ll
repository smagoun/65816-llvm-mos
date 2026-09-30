; Pin: i32 shifts by 16 or more are half moves plus at most an i16 shift,
; not __lshrsi3 / __ashlsi3 / __ashrsi3 calls.  `(u16)(x >> 16)`, the high
; word, is the high half itself.  (Counts below 16 are pinned in
; shift-const-inline.ll.)
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define i16 @hiword(i32 %x) {
; CHECK-LABEL: hiword:
; CHECK-NOT:   jsl
; CHECK:       stx 0xd0
; CHECK-NEXT:  lda 0xd0
; CHECK-NEXT:  rtl
  %s = lshr i32 %x, 16
  %t = trunc i32 %s to i16
  ret i16 %t
}

define i32 @shr20(i32 %x) {
; CHECK-LABEL: shr20:
; CHECK-NOT:   jsl
; CHECK:       lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  ldx #0x0
; CHECK:       rtl
  %s = lshr i32 %x, 20
  ret i32 %s
}

define i32 @shl16(i32 %x) {
; CHECK-LABEL: shl16:
; CHECK-NOT:   jsl
; CHECK:       tax
; CHECK-NEXT:  lda #0x0
; CHECK-NEXT:  rtl
  %s = shl i32 %x, 16
  ret i32 %s
}

define i32 @sar16(i32 %x) {
; CHECK-LABEL: sar16:
; CHECK-NOT:   jsl
; CHECK:       rtl
  %s = ashr i32 %x, 16
  ret i32 %s
}

define i32 @sar31(i32 %x) {
; CHECK-LABEL: sar31:
; CHECK-NOT:   jsl
; CHECK:       rtl
  %s = ashr i32 %x, 31
  ret i32 %s
}

; SRA by 17..30: the high half shifted arithmetically (a logical shift,
; then ^ M - M to spread the new sign bit) and a high word of sign fill.
define i32 @sar20(i32 %x) {
; CHECK-LABEL: sar20:
; CHECK-NOT:   jsl
; CHECK:       asl a
; CHECK-NEXT:  lda #0x0
; CHECK-NEXT:  adc #0xffff
; CHECK-NEXT:  eor #0xffff
; CHECK:       lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  eor #0x800
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xf800
; CHECK:       rtl
  %s = ashr i32 %x, 20
  ret i32 %s
}
