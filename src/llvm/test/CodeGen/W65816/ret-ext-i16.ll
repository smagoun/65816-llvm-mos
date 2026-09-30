; Pin: a signext / zeroext return (clang puts one on every short, char and
; bool return) is extended to A's 16 bits only.  The default widened it to
; i32 and filled X with the sign (`asl a ; lda #0 ; adc #$ffff ; eor
; #$ffff ; tax`, plus a stack slot to keep A) or with zero (`ldx #0`),
; which no caller reads: the ABI returns 16 bits in A, and a caller that
; wants the value wider extends it itself (see `widen`).
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define signext i16 @sret(i16 signext %x) {
; CHECK-LABEL: sret:
; CHECK:       rep #0x30
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  eor #0x1000
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xf000
; CHECK-NEXT:  rtl
  %s = ashr i16 %x, 3
  ret i16 %s
}

define zeroext i16 @zret(i16 zeroext %x) {
; CHECK-LABEL: zret:
; CHECK:       rep #0x30
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  rtl
  %s = lshr i16 %x, 1
  ret i16 %s
}

define signext i8 @cret(i8 signext %x) {
; CHECK-LABEL: cret:
; CHECK-NOT:   tax
; CHECK-NOT:   ldx
; CHECK:       rtl
  %s = add i8 %x, 1
  ret i8 %s
}

declare signext i16 @sext16(i16 signext)

; The caller widens the result itself; nothing reads X after the call.
define i32 @widen(i16 %x) {
; CHECK-LABEL: widen:
; CHECK:       jsl sext16
; CHECK-NOT:   txa
; CHECK-NOT:   stx
; CHECK:       rtl
  %r = call signext i16 @sext16(i16 signext %x)
  %w = sext i16 %r to i32
  ret i32 %w
}
