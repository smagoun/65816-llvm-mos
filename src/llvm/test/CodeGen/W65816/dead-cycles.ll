; The high half of an i32 counter that only indexes the data bank is read by
; nothing but its own step (W65816DeadCycles.cpp): one counter, one step.
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

@dx = external global [9 x i16]
@dy = external global [9 x i16]

declare i16 @visit(i16, i16)

; CHECK-LABEL: walk:
; CHECK-NOT: {{adc #0x0|bcc .Ltmp}}
; CHECK: rtl
define void @walk(i16 %x, i16 %y) {
entry:
  br label %loop
loop:
  %off = phi i32 [ 2, %entry ], [ %next, %loop ]
  %n = phi i16 [ 8, %entry ], [ %left, %loop ]
  %px = getelementptr i8, ptr @dx, i32 %off
  %vx = load i16, ptr %px
  %py = getelementptr i8, ptr @dy, i32 %off
  %vy = load i16, ptr %py
  %sx = add i16 %vx, %x
  %sy = add i16 %vy, %y
  %r = call i16 @visit(i16 %sx, i16 %sy)
  %next = add i32 %off, 2
  %left = add i16 %n, -1
  %done = icmp eq i16 %left, 0
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; The high half is read after the loop: it stays.
; CHECK-LABEL: kept:
; CHECK: bcc .Ltmp
; CHECK: inc a
; CHECK: rtl
define i32 @kept(i16 %x) {
entry:
  br label %loop
loop:
  %off = phi i32 [ 2, %entry ], [ %next, %loop ]
  %px = getelementptr i8, ptr @dx, i32 %off
  %vx = load i16, ptr %px
  %r = call i16 @visit(i16 %vx, i16 %x)
  %next = add i32 %off, 2
  %done = icmp eq i16 %r, 0
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %next
}
