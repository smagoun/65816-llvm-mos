; In a frame over 200 bytes the far slots are reached through the frame
; pointer in $F6, which every callee may move.  The code that sets it up
; again after a call comes from ADJCALLSTACKUP, and the fast register
; allocator put a reload between the two: it read its slot through the
; callee's frame pointer.
;
; RUN: llc -mtriple=w65816 -O0 -stop-after=prologepilog < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

declare void @leaf()
@g = external global i16

; CHECK-LABEL: name: f
; CHECK:       JSLpseudo32 @leaf
; CHECK-NEXT:  {{TAY|TSC}}
; CHECK-NOT:   LDA_
; CHECK:       STA_DP 246
; CHECK-NEXT:  STZ_DP 248
; CHECK:       LDA_
define i16 @f() {
  %pad = alloca [300 x i8], align 1
  store i16 0, ptr %pad
  call void @leaf()
  ret i16 0
}
