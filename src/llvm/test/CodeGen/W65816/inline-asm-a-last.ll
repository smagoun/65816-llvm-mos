; The operands of an inline asm go to their registers in the order they are
; written, but the way to Y is through A: with A loaded first, the fast
; register allocator reloaded the Y operand over it and greedy ran out of
; registers.  A is loaded last.
;
; RUN: llc -mtriple=w65816 -O0 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

; CHECK-LABEL: sub:
; CHECK:       tay
; CHECK-NOT:   tay
; CHECK:       {{lda|txa}}
; CHECK-NEXT:  ;APP
define i16 @sub(i16 %x, i16 %y) {
  %r = call i16 asm sideeffect "sty 0xfa", "={a},{a},{y}"(i16 %x, i16 %y)
  ret i16 %r
}
