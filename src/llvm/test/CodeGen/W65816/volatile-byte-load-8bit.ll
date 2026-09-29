; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
;
; Pin: a VOLATILE i8 load through a far pointer is a true 8-bit bus read,
; `sep #$20 ; lda [$e0],y ; rep #$20` (the atomic LDB_DPIndLongY pseudo).
;
; A byte load is otherwise a 16-bit `lda [$e0],y` followed by a mask, which
; also reads address+1.  For memory that is harmless and cheaper, so plain
; byte loads keep it; for I/O it is a phantom read of the neighbouring
; register with that register's read side effects.  On the IIgs SCC (four
; adjacent registers at $C038-$C03B) a channel-B data read at $C03A popped
; channel A's receive FIFO at $C03B (claudeDocs/LLVM816-ASKS.md #7 in
; JoeyLib).  Constant-address byte loads and every byte store were already
; 8-bit.
;
; vol_byte:     plain pointer, LDAptr32.
; vol_byte_off: pointer + constant, LDAptr32Off (offset goes in Y).
; vol_sbyte:    sign-extending volatile byte load, same 8-bit read.
; plain_byte:   non-volatile byte load keeps the 16-bit read + mask.
; vol_word:     volatile i16 load is a 16-bit read, no mode switch.

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"
target triple = "w65816"

; CHECK-LABEL: vol_byte:
; CHECK:       sep #0x20
; CHECK-NEXT:  lda [0xe0], y
; CHECK-NEXT:  rep #0x20
; CHECK-NEXT:  and #0xff
define zeroext i8 @vol_byte(ptr %p) {
entry:
  %v = load volatile i8, ptr %p, align 1
  ret i8 %v
}

; CHECK-LABEL: vol_byte_off:
; CHECK:       ldy #0x2
; CHECK-NEXT:  sep #0x20
; CHECK-NEXT:  lda [0xe0], y
; CHECK-NEXT:  rep #0x20
define zeroext i8 @vol_byte_off(ptr %p) {
entry:
  %a = getelementptr inbounds i8, ptr %p, i32 2
  %v = load volatile i8, ptr %a, align 1
  ret i8 %v
}

; CHECK-LABEL: vol_sbyte:
; CHECK:       sep #0x20
; CHECK-NEXT:  lda [0xe0], y
; CHECK-NEXT:  rep #0x20
define signext i8 @vol_sbyte(ptr %p) {
entry:
  %v = load volatile i8, ptr %p, align 1
  ret i8 %v
}

; CHECK-LABEL: plain_byte:
; CHECK-NOT:   sep
; CHECK:       lda [0xe0], y
; CHECK-NEXT:  and #0xff
define zeroext i8 @plain_byte(ptr %p) {
entry:
  %v = load i8, ptr %p, align 1
  ret i8 %v
}

; CHECK-LABEL: vol_word:
; CHECK-NOT:   sep
; CHECK:       lda [0xe0], y
; CHECK-NOT:   sep
; CHECK:       rtl
define zeroext i16 @vol_word(ptr %p) {
entry:
  %v = load volatile i16, ptr %p, align 2
  ret i16 %v
}
