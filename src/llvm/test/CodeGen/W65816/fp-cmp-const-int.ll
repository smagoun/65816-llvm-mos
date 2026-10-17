; Pin: a float / double compare that the operand's bits alone decide is an
; integer compare, not a soft-float libcall (combineFPSetCCConst).
; InstCombine makes `(bits & ~sign) == 0` into `fcmp oeq x, 0.0` and a
; magnitude test against the exponent mask into `fcmp uno x, 0.0` or
; `fcmp olt fabs(x), C`; each used to call __eqsf2 / __unordsf2 / __ltsf2.
;
;   x == +-0.0          (bits & 0x7fff..) == 0, the sign word masked
;   x == C (C != 0)      bits == bits(C)
;   x uno / ord C        (bits & 0x7fff..) > / <= bits(+inf)
;   fabs(x) < C, C >= 0  (bits & 0x7fff..) < bits(C), unsigned
;   x > 0.0              bits in [1, bits(+inf)]: (bits - 1) < 0x7f800000
;   x ult 0.0 (double)   !(x >= 0): two compares (bits <= inf, bits == -0),
;                        still no libcall
;
; Compares of two variables, and relational compares against a constant
; other than a zero (x < 2.5), stay libcalls.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target triple = "w65816"

define i16 @f_oeq0(float %x) {
; CHECK-LABEL: f_oeq0:
; CHECK-NOT:   jsl
; CHECK:       and #0x7fff
; CHECK:       rtl
  %c = fcmp oeq float %x, 0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @f_une_m0(float %x) {
; CHECK-LABEL: f_une_m0:
; CHECK-NOT:   jsl
; CHECK:       and #0x7fff
; CHECK:       bne
; CHECK:       rtl
  %c = fcmp une float %x, -0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @f_oeq1(float %x) {
; CHECK-LABEL: f_oeq1:
; CHECK-NOT:   jsl
; CHECK:       eor #0x3f80
; CHECK:       rtl
  %c = fcmp oeq float %x, 1.0
  %r = zext i1 %c to i16
  ret i16 %r
}

; isnan: |bits| >= 0x7f800001, one CMP/SBC chain.
define i16 @f_uno(float %x) {
; CHECK-LABEL: f_uno:
; CHECK-NOT:   jsl
; CHECK:       and #0x7fff
; CHECK:       cmp #0x1
; CHECK:       sbc #0x7f80
; CHECK-NEXT:  lda #0x1
; CHECK-NEXT:  bcs
; CHECK:       rtl
  %c = fcmp uno float %x, 0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @f_fabs_olt(float %x) {
; CHECK-LABEL: f_fabs_olt:
; CHECK-NOT:   jsl
; CHECK:       and #0x7fff
; CHECK:       cmp #0x4020
; CHECK-NEXT:  lda #0x1
; CHECK-NEXT:  bcc
; CHECK:       rtl
  %a = call float @llvm.fabs.f32(float %x)
  %c = fcmp olt float %a, 2.5
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @f_ogt0(float %x) {
; CHECK-LABEL: f_ogt0:
; CHECK-NOT:   jsl
; CHECK:       adc #0xffff
; CHECK:       adc #0xffff
; CHECK:       cmp #0x7f80
; CHECK-NEXT:  lda #0x1
; CHECK-NEXT:  bcc
; CHECK:       rtl
  %c = fcmp ogt float %x, 0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @f_olt_var(float %x, float %y) {
; CHECK-LABEL: f_olt_var:
; CHECK:       jsl __ltsf2
; CHECK:       rtl
  %c = fcmp olt float %x, %y
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @f_olt25(float %x) {
; CHECK-LABEL: f_olt25:
; CHECK:       jsl __ltsf2
; CHECK:       rtl
  %c = fcmp olt float %x, 2.5
  %r = zext i1 %c to i16
  ret i16 %r
}

; The sign word (the 4th, on the stack) is masked; all four words ORed.
define i16 @d_oeq0(double %x) {
; CHECK-LABEL: d_oeq0:
; CHECK-NOT:   jsl
; CHECK:       lda #0x7fff
; CHECK-NEXT:  and 0x{{[0-9a-f]+}}, s
; CHECK:       ora 0x{{[0-9a-f]+}}, s
; CHECK:       rtl
  %c = fcmp oeq double %x, 0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

; !isnan: |bits| < 0x7ff0000000000001 as one four-word CMP/SBC chain.
define i16 @d_ord(double %x) {
; CHECK-LABEL: d_ord:
; CHECK-NOT:   jsl
; CHECK:       cmp #0x1
; CHECK-NEXT:  lda 0xd0
; CHECK-NEXT:  sbc #0x0
; CHECK-NEXT:  lda 0x6, s
; CHECK-NEXT:  sbc #0x0
; CHECK-NEXT:  lda 0x1, s
; CHECK-NEXT:  sbc #0x7ff0
; CHECK-NEXT:  bcc
; CHECK:       rtl
  %c = fcmp ord double %x, 0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @d_ult0(double %x) {
; CHECK-LABEL: d_ult0:
; CHECK-NOT:   jsl
; CHECK:       eor #0x8000
; CHECK:       sbc #0x7ff0
; CHECK:       rtl
  %c = fcmp ult double %x, 0.0
  %r = zext i1 %c to i16
  ret i16 %r
}

declare float @llvm.fabs.f32(float)
