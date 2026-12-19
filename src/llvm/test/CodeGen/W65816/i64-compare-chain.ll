; Pin: an i64 compare is one four-word CMP/SBC chain (lowerI32Cmp, reached
; from the type legalizer: SETCC / BR_CC / SELECT_CC are Custom for i64),
; not the generic expansion's per-half compares joined by selects.
;
;   lda a.w0 ; cmp b.w0 ; lda a.w1 ; sbc b.w1 ; ... ; sbc b.w3 ; bcc/bcs
;
; Signed predicates test the sign of the last SBC, turned where it overflowed
; (a constant: both top words biased by 0x8000).  Constant low words of 0
; drop out of the chain (x < 0x100000000 compares words 2 and 3 only).
; eq / ne stay the type legalizer's own expansion, which ORs the four XORs
; together and tests once.  Its expansion of the ordered predicates was ~50
; instructions per compare, and the baseline compiler answered 63 of the
; i64 smoke check's value-form compares against constants wrongly
; (StackRelToImg promoted an incoming argument word to DP; see
; stackrel-to-img-arg-slot.ll).
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target triple = "w65816"

@sink = global i16 0

; a.w0 in A, a.w1 in X, the rest on the stack.
define void @br_ult(i64 %a, i64 %b) {
; CHECK-LABEL: br_ult:
; CHECK:       stx 0xd0
; CHECK-NEXT:  sta 0xd2
; CHECK-NEXT:  cmp 0x8, s
; CHECK-NEXT:  lda 0xd0
; CHECK-NEXT:  sbc 0xa, s
; CHECK-NEXT:  lda 0x4, s
; CHECK-NEXT:  sbc 0xc, s
; CHECK-NEXT:  lda 0x6, s
; CHECK-NEXT:  sbc 0xe, s
; CHECK-NEXT:  bcs
; CHECK:       rtl
entry:
  %c = icmp ult i64 %a, %b
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @sink
  ret void
f:
  store volatile i16 2, ptr @sink
  ret void
}

define i16 @va_slt(i64 %a, i64 %b) {
; CHECK-LABEL: va_slt:
; CHECK-NOT:   eor
; CHECK:       cmp 0x8, s
; CHECK:       sbc 0xa, s
; CHECK-NEXT:  lda 0x4, s
; CHECK-NEXT:  sbc 0xc, s
; CHECK-NEXT:  lda 0x6, s
; CHECK-NEXT:  sbc 0xe, s
; CHECK-NEXT:  bvc
; CHECK-NEXT:  eor #0x8000
; CHECK:       {{bmi|bpl|bcs|bcc}}
; CHECK:       rtl
  %c = icmp slt i64 %a, %b
  %r = zext i1 %c to i16
  ret i16 %r
}

; A select on the compare branches straight on the chain's carry.
define i16 @se_uge(i64 %a, i64 %b) {
; CHECK-LABEL: se_uge:
; CHECK:       cmp 0x8, s
; CHECK:       sbc 0xe, s
; CHECK-NEXT:  bcs
; CHECK:       lda #0x7
; CHECK:       lda #0x9
  %c = icmp uge i64 %a, %b
  %r = select i1 %c, i16 9, i16 7
  ret i16 %r
}

; x > 0x7ff0000000000000 is x >= 0x7ff0000000000001.
define i16 @va_ugtK(i64 %a) {
; CHECK-LABEL: va_ugtK:
; CHECK:       cmp #0x1
; CHECK-NEXT:  lda 0xd0
; CHECK-NEXT:  sbc #0x0
; CHECK-NEXT:  lda 0x4, s
; CHECK-NEXT:  sbc #0x0
; CHECK-NEXT:  lda 0x6, s
; CHECK-NEXT:  sbc #0x7ff0
; CHECK-NEXT:  bcs
; CHECK:       rtl
  %c = icmp ugt i64 %a, 9218868437227405312
  %r = zext i1 %c to i16
  ret i16 %r
}

; Two zero low words: only words 2 and 3 are compared.
define i16 @va_ultHiK(i64 %a) {
; CHECK-LABEL: va_ultHiK:
; CHECK-NOT:   0xd0
; CHECK:       lda 0x4, s
; CHECK-NEXT:  cmp #0x1
; CHECK-NEXT:  txa
; CHECK-NEXT:  sbc #0x0
; CHECK-NEXT:  bcc
; CHECK:       rtl
  %c = icmp ult i64 %a, 4294967296
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @va_eq(i64 %a, i64 %b) {
; CHECK-LABEL: va_eq:
; CHECK:       tcs
; CHECK-NOT:   sbc
; CHECK-DAG:   eor 0x12, s
; CHECK-DAG:   eor 0x10, s
; CHECK-DAG:   eor 0x14, s
; CHECK-DAG:   eor 0x16, s
; CHECK-NOT:   sbc
; CHECK:       beq
; CHECK:       rtl
  %c = icmp eq i64 %a, %b
  %r = zext i1 %c to i16
  ret i16 %r
}
