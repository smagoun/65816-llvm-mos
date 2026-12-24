; W65816NarrowI32Mul makes an i32 counter that only an i16 multiply reads an
; i16 one.  W65816CounterFold may have ended the loop on the stepped value's low
; 16 bits: that use has to move to the new counter too.  It became undef, and
; the loop ran once.
;
; RUN: llc -mtriple=w65816 -O2 -start-before=w65816-narrow-i32-mul -stop-after=w65816-narrow-i32-mul -o - %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

; CHECK-LABEL: define {{.*}}@sum(
; CHECK: loop:
; CHECK: [[IV:%.*]] = phi i16
; CHECK-NOT: undef
; CHECK: [[NEXT:%.*]] = add i16 [[IV]], 1
; CHECK-NOT: undef
; CHECK: icmp {{(eq|ne)}} i16 [[NEXT]]
; CHECK: ret i32
define i32 @sum(i16 noundef %n) {
entry:
  %any = icmp sgt i16 %n, 0
  br i1 %any, label %ahead, label %none
ahead:
  %last = add i16 %n, -1
  %end = add i16 %last, 1
  br label %loop
loop:
  %i = phi i32 [ 0, %ahead ], [ %i.next, %loop ]
  %s = phi i32 [ 0, %ahead ], [ %s.next, %loop ]
  %m = mul i32 %i, 6
  %s.next = add i32 %s, %m
  %i.next = add nuw nsw i32 %i, 1
  %low = trunc i32 %i.next to i16
  %done = icmp eq i16 %low, %end
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %s.next
none:
  ret i32 0
}
