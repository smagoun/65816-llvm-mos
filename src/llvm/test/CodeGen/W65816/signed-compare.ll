; RUN: llc -O2 -mtriple=w65816 -o - %s | FileCheck %s
;
; A signed compare of two variables is the sign of their difference, turned
; where the subtraction overflowed: no EOR of each operand, and no CMP #0
; before the branch.  Against a constant it is still one EOR and a CMP; where
; the operands cannot overflow or have the same sign, a CMP alone.

target triple = "w65816"

@g = external global i16
declare void @f()

; CHECK-LABEL: lessMem:
; CHECK-NOT:   eor
; CHECK:       sec
; CHECK-NEXT:  sbc g
; CHECK-NEXT:  bvc [[L:.Ltmp[0-9]+]]
; CHECK-NEXT:  eor #0x8000
; CHECK-NEXT:  [[L]]:
; CHECK-NEXT:  {{bmi|bpl}}
define void @lessMem(i16 %a) {
  %b = load i16, ptr @g
  %c = icmp slt i16 %a, %b
  br i1 %c, label %t, label %e
t:
  call void @f()
  br label %e
e:
  ret void
}

; The top halves' SBC likewise.
; CHECK-LABEL: lessLong:
; CHECK-NOT:   eor
; CHECK:       cmp
; CHECK:       sbc
; CHECK-NEXT:  bvc [[M:.Ltmp[0-9]+]]
; CHECK-NEXT:  eor #0x8000
; CHECK-NEXT:  [[M]]:
; CHECK-NEXT:  {{bmi|bpl}}
define void @lessLong(i32 %a, i32 %b) {
  %c = icmp slt i32 %a, %b
  br i1 %c, label %t, label %e
t:
  call void @f()
  br label %e
e:
  ret void
}

; CHECK-LABEL: lessConst:
; CHECK:       eor #0x8000
; CHECK-NEXT:  cmp #0x8064
define void @lessConst(i16 %a) {
  %c = icmp slt i16 %a, 100
  br i1 %c, label %t, label %e
t:
  call void @f()
  br label %e
e:
  ret void
}

; x >> 1 is within +-16384: x - 100 cannot overflow.
; CHECK-LABEL: noOverflow:
; CHECK-NOT:   eor #0x8000
; CHECK:       cmp #0x64
; CHECK-NEXT:  {{bmi|bpl}}
define void @noOverflow(i16 %a) {
  %h = ashr i16 %a, 1
  %c = icmp slt i16 %h, 100
  br i1 %c, label %t, label %e
t:
  call void @f()
  br label %e
e:
  ret void
}
