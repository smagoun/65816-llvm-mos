; Pin: every constant shift is inline.  i16 SRA by 1 and 2 is the
; `cmp #$8000 ; ror a` pair (CMP puts the sign in C), by 3..14 a logical
; shift and then ^ M - M with M the new sign bit (the combiner turns the
; subtract into `clc ; adc #-M`), by 15 the sign fill.  i32 shifts by
; 1..15 are i16 shifts of the halves and an OR; the __ashlsi3 / __lshrsi3
; / __ashrsi3 loops (~26 cycles a bit plus the call) only serve variable
; counts, and __ashrhi3 likewise for i16.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define i16 @sra1(i16 %x) {
; CHECK-LABEL: sra1:
; CHECK:       cmp #0x8000
; CHECK-NEXT:  ror a
; CHECK-NEXT:  rtl
  %s = ashr i16 %x, 1
  ret i16 %s
}

define i16 @sra2(i16 %x) {
; CHECK-LABEL: sra2:
; CHECK:       cmp #0x8000
; CHECK-NEXT:  ror a
; CHECK-NEXT:  cmp #0x8000
; CHECK-NEXT:  ror a
; CHECK-NEXT:  rtl
  %s = ashr i16 %x, 2
  ret i16 %s
}

define i16 @sra3(i16 %x) {
; CHECK-LABEL: sra3:
; CHECK:       lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  eor #0x1000
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xf000
; CHECK-NEXT:  rtl
  %s = ashr i16 %x, 3
  ret i16 %s
}

define i16 @sra9(i16 %x) {
; CHECK-LABEL: sra9:
; CHECK:       xba
; CHECK-NEXT:  and #0xff
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  eor #0x40
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xffc0
; CHECK-NEXT:  rtl
  %s = ashr i16 %x, 9
  ret i16 %s
}

; A variable count still calls the helper.
define i16 @srav(i16 %x, i16 %n) {
; CHECK-LABEL: srav:
; CHECK:       jsl __ashrhi3
  %s = ashr i16 %x, %n
  ret i16 %s
}

define i32 @sar9(i32 %x) {
; CHECK-LABEL: sar9:
; CHECK-NOT:   jsl
; CHECK:       eor #0x40
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xffc0
; CHECK-NEXT:  tax
; CHECK:       rtl
  %s = ashr i32 %x, 9
  ret i32 %s
}

define i32 @shl11(i32 %x) {
; CHECK-LABEL: shl11:
; CHECK-NOT:   jsl
; CHECK:       xba
; CHECK-NEXT:  and #0xff00
; CHECK-NEXT:  asl a
; CHECK-NEXT:  asl a
; CHECK-NEXT:  asl a
; CHECK:       rtl
  %s = shl i32 %x, 11
  ret i32 %s
}

define i32 @shr7(i32 %x) {
; CHECK-LABEL: shr7:
; CHECK-NOT:   jsl
; CHECK:       rtl
  %s = lshr i32 %x, 7
  ret i32 %s
}
