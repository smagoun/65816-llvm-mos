; A select whose two arms are the same value is that value: no compare, no
; branch.  A 0/1 boolean widened to i32 (a returned bool, a zext to i32) is
; split into a select per half, and the high half's arms are both 0.  The
; legalizer lowers each new i16 SELECT_CC at once, so the DAG combiner's
; same-arms fold never saw it: each one left a second compare of the value,
; a branch to the next instruction and a PHI spilled to a slot.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target triple = "w65816"

@keys = external global [60 x i8]

; One compare of the loaded byte, one branch on it.
define zeroext i1 @keyDown(i16 zeroext %key) {
; CHECK-LABEL: keyDown:
; CHECK:       lda keys, x
; CHECK:       bne .LBB0_3
; CHECK-NOT:   b{{eq|ne}}
; CHECK:       rtl
entry:
  %cmp = icmp ugt i16 %key, 59
  br i1 %cmp, label %return, label %if.end

if.end:
  %idx = zext nneg i16 %key to i32
  %p = getelementptr inbounds i8, ptr @keys, i32 %idx
  %v = load i8, ptr %p, align 1
  %t = icmp ne i8 %v, 0
  br label %return

return:
  %r = phi i1 [ %t, %if.end ], [ false, %entry ]
  ret i1 %r
}

; The high half is the constant, the low half the one select.
define i32 @isZero32(i16 %a) {
; CHECK-LABEL: isZero32:
; CHECK:       beq .LBB1_2
; CHECK-NOT:   b{{eq|ne}}
; CHECK:       ldx #0x0
; CHECK:       rtl
  %c = icmp eq i16 %a, 0
  %r = zext i1 %c to i32
  ret i32 %r
}
