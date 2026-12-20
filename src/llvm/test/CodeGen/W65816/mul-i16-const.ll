; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; A 16-bit multiply by a constant of at most three digits is shifts and adds.

; 32 + 16 + 2: no subtraction
; CHECK-LABEL: mul50:
; CHECK-NOT: __mulhi3
; CHECK-NOT: sbc
; CHECK: rtl
define i16 @mul50(i16 %x) {
  %r = mul i16 %x, 50
  ret i16 %r
}

; 64 + 8 - 1
; CHECK-LABEL: mul71:
; CHECK-NOT: __mulhi3
; CHECK: sbc
; CHECK: rtl
define i16 @mul71(i16 %x) {
  %r = mul i16 %x, 71
  ret i16 %r
}

; four digits: the call
; CHECK-LABEL: mul171:
; CHECK: __mulhi3
define i16 @mul171(i16 %x) {
  %r = mul i16 %x, 171
  ret i16 %r
}

; CHECK-LABEL: mulvar:
; CHECK: __mulhi3
define i16 @mulvar(i16 %x, i16 %y) {
  %r = mul i16 %x, %y
  ret i16 %r
}
