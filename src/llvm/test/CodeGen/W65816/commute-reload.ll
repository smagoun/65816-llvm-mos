; Pin: W65816CommuteReload folds a load into the commutative op that
; follows it when the op's other operand is the word A was just stored to:
; `sta 0x1, s ; lda 0xd0 ; ora 0x1, s` is `sta 0x1, s ; ora 0xd0` (A
; already equals the slot).  A far pointer's null test, at the top of
; nearly every JoeyLib entry point, is the common case: 4 cycles and 2
; bytes each.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_COMMUTE_RELOAD=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

declare void @f(ptr)

; CHECK-LABEL: nullTest:
; CHECK:       stx 0xd0
; CHECK-NEXT:  sta 0x1, s
; CHECK-NEXT:  ora 0xd0
; CHECK-NEXT:  beq
; OFF-LABEL:   nullTest:
; OFF:         stx 0xd0
; OFF-NEXT:    sta 0x1, s
; OFF-NEXT:    lda 0xd0
; OFF-NEXT:    ora 0x1, s
; OFF-NEXT:    beq
define void @nullTest(ptr %p) {
entry:
  %c = icmp eq ptr %p, null
  br i1 %c, label %done, label %call
call:
  call void @f(ptr %p)
  br label %done
done:
  ret void
}
