; Pin: a far-pointer access at `p + zext(i) + K` puts i + K in Y when that
; sum provably fits 16 bits (`[dp],Y` adds Y to the whole 24-bit pointer,
; as the i32 add carried into the bank byte).  It used to compute p + i
; with an i32 add (`clc ; adc ; sta ; lda ; adc #0 ; sta`) and stage that
; into $E0 / $E2.  Space Taxi's glyph lookups (`sim->glyphSlot[ch]`, a u8
; index at offset 0x215c) were the motivating case.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

; u8 index plus a field offset: Y = ch + 0x215c, no i32 add.
define i8 @byteIndexOffset(ptr %sim, i8 zeroext %ch) {
; CHECK-LABEL: byteIndexOffset:
; CHECK:       and #0xff
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0x215c
; CHECK-NEXT:  tay
; CHECK-NOT:   adc #0x0
; CHECK:       lda [0x{{[0-9a-f]+}}], y
; CHECK:       rtl
  %f = getelementptr inbounds i8, ptr %sim, i32 8540
  %i = zext i8 %ch to i32
  %p = getelementptr inbounds i8, ptr %f, i32 %i
  %v = load i8, ptr %p, align 1
  ret i8 %v
}

; A full u16 index at offset 0: Y = i.
define void @storeWord16(ptr %p, i16 %i, i16 %v) {
; CHECK-LABEL: storeWord16:
; CHECK-NOT:   adc #0x0
; CHECK:       tay
; CHECK-NOT:   adc #0x0
; CHECK:       sta [0x{{[0-9a-f]+}}], y
; CHECK:       rtl
  %i32 = zext i16 %i to i32
  %q = getelementptr inbounds i8, ptr %p, i32 %i32
  store i16 %v, ptr %q, align 1
  ret void
}

; A u16 index plus a nonzero offset could carry past Y's 16 bits: the
; i32 add stays.
define i8 @word16IndexOffset(ptr %p, i16 %i) {
; CHECK-LABEL: word16IndexOffset:
; CHECK:       adc #0x0
; CHECK:       rtl
  %f = getelementptr inbounds i8, ptr %p, i32 4
  %i32 = zext i16 %i to i32
  %q = getelementptr inbounds i8, ptr %f, i32 %i32
  %v = load i8, ptr %q, align 1
  ret i8 %v
}

; A signed index may be negative: no fold.
define i8 @signedIndex(ptr %p, i16 %i) {
; CHECK-LABEL: signedIndex:
; CHECK:       adc
; CHECK:       rtl
  %i32 = sext i16 %i to i32
  %q = getelementptr inbounds i8, ptr %p, i32 %i32
  %v = load i8, ptr %q, align 1
  ret i8 %v
}
