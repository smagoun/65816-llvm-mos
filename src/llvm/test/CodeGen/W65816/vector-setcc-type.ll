; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

; A compare of vectors has one result per element.  It had a single i32 one,
; so the "is the divisor 1?" of a signed division by powers of two was asked
; once for all elements, and the whole dividend came back undivided.

; CHECK-LABEL: div_1_4:
; CHECK:       cmp #0x8000
; CHECK-NEXT:  ror a
; CHECK-NEXT:  cmp #0x8000
; CHECK-NEXT:  ror a
; CHECK:       rtl
define <2 x i16> @div_1_4(<2 x i16> %a) {
  %r = sdiv <2 x i16> %a, <i16 1, i16 4>
  ret <2 x i16> %r
}
