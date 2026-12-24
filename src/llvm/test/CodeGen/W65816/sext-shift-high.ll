; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
;
; (sext i16 to i32) << 1: the high word is the sign fill alone, with no bits
; to bring over from the low word.

target triple = "w65816"

; CHECK-LABEL: elem:
; CHECK:      eor #0xffff
; CHECK-NOT:  ora
; CHECK-NOT:  rol
; CHECK:      rtl
define i16 @elem(ptr %p, i16 %i) {
  %x = sext i16 %i to i32
  %q = getelementptr i16, ptr %p, i32 %x
  %v = load i16, ptr %q
  ret i16 %v
}
