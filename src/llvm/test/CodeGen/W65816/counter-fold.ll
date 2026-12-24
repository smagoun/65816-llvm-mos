; Pin W65816CounterFold: a counter kept only to end its loop goes, and the
; loop ends on another counter's low 16 bits, where those differ in every
; turn the loop can take.
;
; RUN: llc -mtriple=w65816 -O2 -stop-after=w65816-counter-fold -o - %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"


; 40 turns of 2 bytes: the pointer ends 80 on.
; CHECK-LABEL: define {{.*}}@constantTurns(
; CHECK: [[END:%.*]] = add i16 {{%.*}}, 80
; CHECK: loop:
; CHECK-NOT: phi i16 [ 40
; CHECK: icmp eq i16 {{%.*}}, [[END]]
define i16 @constantTurns(ptr noundef %p) {
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s.next, %loop ]
  %q = getelementptr inbounds i16, ptr %p, i16 %i
  %v = load i16, ptr %q, align 2
  %s.next = add i16 %s, %v
  %i.next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %i.next, 40
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %s.next
}

; At most 1000 turns, from the test ahead of the loop: the end is computed
; there, once.
; CHECK-LABEL: define {{.*}}@variableTurns(
; CHECK: [[BYTES:%.*]] = mul i16 {{%.*}}, 2
; CHECK: [[END:%.*]] = add i16 {{%.*}}, [[BYTES]]
; CHECK: loop:
; CHECK: icmp eq i16 {{%.*}}, [[END]]
define i16 @variableTurns(ptr noundef %p, i16 noundef zeroext %n) {
entry:
  %less = add i16 %n, -1
  %ok = icmp ult i16 %less, 1000
  br i1 %ok, label %ahead, label %none
ahead:
  br label %loop
loop:
  %i = phi i16 [ 0, %ahead ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %ahead ], [ %s.next, %loop ]
  %q = getelementptr inbounds i16, ptr %p, i16 %i
  %v = load i16, ptr %q, align 2
  %s.next = add i16 %s, %v
  %i.next = add nuw i16 %i, 1
  %done = icmp eq i16 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %s.next
none:
  ret i16 0
}

; Up to 65535 turns of 2 bytes: the pointer's low word comes round again, so
; the loop keeps its counter.
; CHECK-LABEL: define {{.*}}@tooFar(
; CHECK-NOT: ptrtoint
; CHECK: loop:
; CHECK: icmp eq i16 %i.next, %n
define i16 @tooFar(ptr noundef %p, i16 noundef zeroext %n) {
entry:
  %any = icmp ne i16 %n, 0
  br i1 %any, label %ahead, label %none
ahead:
  br label %loop
loop:
  %i = phi i16 [ 0, %ahead ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %ahead ], [ %s.next, %loop ]
  %q = getelementptr inbounds i16, ptr %p, i16 %i
  %v = load i16, ptr %q, align 2
  %s.next = add i16 %s, %v
  %i.next = add nuw i16 %i, 1
  %done = icmp eq i16 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %s.next
none:
  ret i16 0
}

; The turn's number is part of the result: that counter stays, and ends the
; loop.
; CHECK-LABEL: define {{.*}}@needed(
; CHECK-NOT: ptrtoint
; CHECK: loop:
; CHECK: icmp eq i16 {{%.*}}, 40
define i16 @needed(ptr noundef %p) {
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %i.next, %loop ]
  %best = phi i16 [ 0, %entry ], [ %best.next, %loop ]
  %q = getelementptr inbounds i16, ptr %p, i16 %i
  %v = load i16, ptr %q, align 2
  %is = icmp eq i16 %v, 7
  %best.next = select i1 %is, i16 %i, i16 %best
  %i.next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %i.next, 40
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %best.next
}

; A start of unknown make is frozen: the counter and its end must agree.
; CHECK-LABEL: define {{.*}}@unknownStart(
; CHECK: [[P:%.*]] = freeze ptr %p
; CHECK: ptrtoint ptr [[P]] to i32
; CHECK: loop:
; CHECK: phi ptr {{.*}}[ [[P]], %entry ]
define i16 @unknownStart(ptr %p) {
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s.next, %loop ]
  %q = getelementptr inbounds i16, ptr %p, i16 %i
  %v = load i16, ptr %q, align 2
  %s.next = add i16 %s, %v
  %i.next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %i.next, 40
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %s.next
}

; `for (long i = 0; i < n; i++) s += table[i];`: the 300 bytes of the table
; bound the turns, so the index's 16 bits end the loop, and the i32 goes.
; CHECK-LABEL: define {{.*}}@boundedByArray(
; CHECK: loop:
; CHECK-NOT: phi i32
; CHECK: icmp ne i16
; CHECK-NOT: icmp {{.*}} i32
; CHECK: ret
@table = global [300 x i8] zeroinitializer
define i16 @boundedByArray(i32 noundef %n) {
entry:
  %any = icmp sgt i32 %n, 0
  br i1 %any, label %ahead, label %none
ahead:
  br label %loop
loop:
  %i = phi i32 [ 0, %ahead ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %ahead ], [ %s.next, %loop ]
  %q = getelementptr inbounds i8, ptr @table, i32 %i
  %v = load i8, ptr %q
  %w = zext i8 %v to i16
  %s.next = add i16 %s, %w
  %i.next = add nuw nsw i32 %i, 1
  %more = icmp slt i32 %i.next, %n
  br i1 %more, label %loop, label %exit
exit:
  ret i16 %s.next
none:
  ret i16 0
}

; An access that some turns skip says nothing about their number.
; CHECK-LABEL: define {{.*}}@skippedAccess(
; CHECK: loop:
; CHECK: phi i32
; CHECK: ret
define i16 @skippedAccess(i32 noundef %n, i32 noundef %m) {
entry:
  %any = icmp sgt i32 %n, 0
  br i1 %any, label %ahead, label %none
ahead:
  br label %loop
loop:
  %i = phi i32 [ 0, %ahead ], [ %i.next, %latch ]
  %s = phi i16 [ 0, %ahead ], [ %s.next, %latch ]
  %in = icmp ult i32 %i, %m
  br i1 %in, label %read, label %latch
read:
  %q = getelementptr inbounds i8, ptr @table, i32 %i
  %v = load i8, ptr %q
  %w = zext i8 %v to i16
  br label %latch
latch:
  %x = phi i16 [ %w, %read ], [ 1, %loop ]
  %s.next = add i16 %s, %x
  %i.next = add nuw nsw i32 %i, 1
  %more = icmp slt i32 %i.next, %n
  br i1 %more, label %loop, label %exit
exit:
  ret i16 %s.next
none:
  ret i16 0
}
