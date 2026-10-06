; Pin: W65816NarrowI32Mul sends an i32 multiply of two sign-extended
; 16-bit values to __mulhisi3 (signed 16x16 -> 32), as it sends one of two
; zero-extended values to __umulhisi3.  `(long)a * b` of two shorts went
; to __mulsi3, whose old loop took 32 steps for any negative operand
; (CoreMark's matrix_mul_matrix: ~330 cycles a call there, 8% of the run).
; A zero-extended byte fits a signed 16-bit value too; a zero-extended
; 16-bit value may not, so that pair keeps __mulsi3.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define i32 @ss(i16 %a, i16 %b) {
; CHECK-LABEL: ss:
; CHECK:       jsl __mulhisi3
  %x = sext i16 %a to i32
  %y = sext i16 %b to i32
  %m = mul i32 %x, %y
  ret i32 %m
}

define i32 @uu(i16 %a, i16 %b) {
; CHECK-LABEL: uu:
; CHECK:       jsl __umulhisi3
  %x = zext i16 %a to i32
  %y = zext i16 %b to i32
  %m = mul i32 %x, %y
  ret i32 %m
}

define i32 @byteTimesShort(i8 %a, i16 %b) {
; CHECK-LABEL: byteTimesShort:
; CHECK:       jsl __mulhisi3
  %x = zext i8 %a to i32
  %y = sext i16 %b to i32
  %m = mul i32 %x, %y
  ret i32 %m
}

define i32 @wordTimesShort(i16 %a, i16 %b) {
; CHECK-LABEL: wordTimesShort:
; CHECK:       jsl __mulsi3
  %x = zext i16 %a to i32
  %y = sext i16 %b to i32
  %m = mul i32 %x, %y
  ret i32 %m
}
