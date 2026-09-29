; Pin: sign tests read the sign bit instead of ordering through the
; 0x8000 bias.  i16 `x < 0` / `x >= 0` (and instcombine's x <= -1 / x > -1)
; are `cmp #0 ; bmi/bpl`, with the cmp dropped after an op that already set
; N, so a load is just `lda ; bmi` (was `lda #$8000 ; eor ; cmp #$8000 ;
; bcc`).  An i32 tests its high half the same way.  An i8's sign is bit 7:
; `and #$80 ; bne`, not an 11-cycle sign extension.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

@g = global i16 0
@sink = global i16 0

define void @lt16(i16 %x) {
; CHECK-LABEL: lt16:
; CHECK-NOT:   eor
; CHECK:       cmp #0x0
; CHECK-NEXT:  bmi
; CHECK:       rtl
  %c = icmp slt i16 %x, 0
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @sink
  ret void
f:
  ret void
}

define void @gtm1_16(i16 %x) {
; CHECK-LABEL: gtm1_16:
; CHECK-NOT:   eor
; CHECK:       cmp #0x0
; CHECK-NEXT:  bmi
; CHECK:       rtl
  %c = icmp sgt i16 %x, -1
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @sink
  ret void
f:
  ret void
}

define void @mem16() {
; CHECK-LABEL: mem16:
; CHECK:       lda g
; CHECK-NEXT:  bmi
; CHECK:       rtl
  %x = load volatile i16, ptr @g
  %c = icmp slt i16 %x, 0
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @sink
  ret void
f:
  ret void
}

define void @lt32(i32 %x) {
; CHECK-LABEL: lt32:
; CHECK:       lda 0xd0
; CHECK-NEXT:  bmi
; CHECK:       rtl
  %c = icmp slt i32 %x, 0
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @sink
  ret void
f:
  ret void
}

define void @lt8(i8 %x) {
; CHECK-LABEL: lt8:
; CHECK:       and #0x80
; CHECK-NEXT:  bne
; CHECK:       rtl
  %c = icmp slt i8 %x, 0
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @sink
  ret void
f:
  ret void
}

; A value through a PHI: the PHI's constant is loaded between the compare
; and the branch, which would clobber N; the test takes the carry form,
; `cmp #$8000 ; bcs`, which the load leaves intact, instead of a PHP/PLP.
define i16 @val16(i16 %x) {
; CHECK-LABEL: val16:
; CHECK-NOT:   php
; CHECK:       cmp #0x8000
; CHECK-NEXT:  lda #0x0
; CHECK-NEXT:  bcs
; CHECK:       rtl
entry:
  %c = icmp slt i16 %x, 0
  br i1 %c, label %t, label %done
t:
  call void asm sideeffect "", "~{memory}"()
  br label %done
done:
  %r = phi i16 [ 1, %t ], [ 0, %entry ]
  ret i16 %r
}
