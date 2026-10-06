; Pin: an i32 multiply whose PRODUCT fits 16 bits is a 16-bit multiply,
; zero-extended (W65816NarrowI32Mul): shifts and adds for a constant, else
; __mulhi3, and a high word of 0 -- not __umulhisi3's 16x16->32 call.
; CoreMark's matrix_mul_matrix_bitextract multiplies a 4-bit field by a
; 7-bit one; `(u32)byte * 6` is a 6-byte record's offset.  Operands that
; only fit 16 bits each keep __umulhisi3.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_NARROW_PRODUCT=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define i32 @byteTimes6(i8 zeroext %x) {
; CHECK-LABEL: byteTimes6:
; CHECK-NOT:   jsl
; CHECK:       asl a
; CHECK:       adc
; CHECK:       ldx #0x0
; CHECK-NEXT:  ply
; OFF-LABEL:   byteTimes6:
; OFF:         jsl __umulhisi3
  %z = zext i8 %x to i32
  %m = mul nuw nsw i32 %z, 6
  ret i32 %m
}

define i32 @fieldProduct(i16 %a, i16 %b) {
; CHECK-LABEL: fieldProduct:
; CHECK:       and #0xf
; CHECK:       jsl __mulhi3
; CHECK-NOT:   jsl
; CHECK:       ldx #0x0
; OFF-LABEL:   fieldProduct:
; OFF:         jsl __umulhisi3
  %x = and i16 %a, 15
  %y = and i16 %b, 127
  %xz = zext i16 %x to i32
  %yz = zext i16 %y to i32
  %m = mul nuw nsw i32 %xz, %yz
  ret i32 %m
}

define i32 @wideProduct(i16 %a, i16 %b) {
; CHECK-LABEL: wideProduct:
; CHECK:       jsl __umulhisi3
  %xz = zext i16 %a to i32
  %yz = zext i16 %b to i32
  %m = mul nuw i32 %xz, %yz
  ret i32 %m
}
