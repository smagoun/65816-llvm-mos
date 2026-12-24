; Pin W65816ShortIndex and what W65816UnLSR does with LSR's leftovers: loops
; over arrays keep 16-bit offsets, `sta flags,x`, not far pointers.
;
; RUN: llc -mtriple=w65816 -O2 -stop-after=w65816-un-lsr -o - %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 -o - %s | FileCheck --check-prefix=ASM %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

@flags = global [4095 x i8] zeroinitializer
@a = global [300 x i16] zeroinitializer
@b = global [300 x i16] zeroinitializer
@bytes = global [300 x i8] zeroinitializer
@big = global [70000 x i8] zeroinitializer

declare i16 @other(i16)


; The sieve.  The inner loop has one 16-bit counter, and the outer one no
; counters for its start (3i + 3) and step (2i + 3), which its body works out.
; CHECK-LABEL: define {{.*}}@sieve(
; CHECK: outer:
; CHECK-NEXT: %i = phi i16
; CHECK-NOT: phi
; CHECK: inner:
; CHECK-NEXT: phi i16 {{.*}}%start,
; CHECK-NOT: phi
; CHECK: add {{.*}}%p
; ASM-LABEL: sieve:
; ASM-NOT: sta [
; ASM: sta flags, x
; ASM-NOT: sta [
; ASM: rtl
define void @sieve() {
entry:
  br label %outer
outer:
  %i = phi i16 [ 0, %entry ], [ %i.next, %latch ]
  %iw = zext nneg i16 %i to i32
  %fi = getelementptr inbounds nuw i8, ptr @flags, i32 %iw
  %f = load i8, ptr %fi
  %unset = icmp eq i8 %f, 0
  br i1 %unset, label %latch, label %prime
prime:
  %i2 = shl nuw nsw i16 %i, 1
  %p = add nuw nsw i16 %i2, 3
  %start = add nuw nsw i16 %p, %i
  %any = icmp ult i16 %start, 4095
  br i1 %any, label %inner, label %latch
inner:
  %k = phi i16 [ %start, %prime ], [ %k.next, %inner ]
  %kw = zext nneg i16 %k to i32
  %fk = getelementptr inbounds nuw i8, ptr @flags, i32 %kw
  store i8 0, ptr %fk
  %k.next = add nuw nsw i16 %k, %p
  %more = icmp ult i16 %k.next, 4095
  br i1 %more, label %inner, label %latch
latch:
  %i.next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %i.next, 4095
  br i1 %done, label %exit, label %outer
exit:
  ret void
}


; a[i] = b[i-1] + b[i+1]: one offset, the differences in the operands.
; CHECK-LABEL: define {{.*}}@neighbours(
; CHECK: loop:
; CHECK: phi i16
; CHECK-NOT: phi
; CHECK: ret void
; ASM-LABEL: neighbours:
; ASM-DAG: b, x
; ASM-DAG: b+4, x
; ASM: sta a+2, x
define void @neighbours() {
entry:
  br label %loop
loop:
  %i = phi i16 [ 1, %entry ], [ %i.next, %loop ]
  %w = zext nneg i16 %i to i32
  %at = getelementptr inbounds nuw i16, ptr @b, i32 %w
  %q0 = getelementptr inbounds i8, ptr %at, i32 -2
  %q1 = getelementptr inbounds i8, ptr %at, i32 2
  %v0 = load i16, ptr %q0
  %v1 = load i16, ptr %q1
  %s = add i16 %v0, %v1
  %q = getelementptr inbounds nuw i16, ptr @a, i32 %w
  store i16 %s, ptr %q
  %i.next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %i.next, 200
  br i1 %done, label %exit, label %loop
exit:
  ret void
}


; a[i] = bytes[i]: one counter, shifted for the larger elements.
; CHECK-LABEL: define {{.*}}@twoSizes(
; CHECK: loop:
; CHECK: [[I:%.*]] = phi i16
; CHECK-NOT: phi
; CHECK: shl i16 [[I]], 1
; CHECK: ret void
define void @twoSizes() {
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %i.next, %loop ]
  %w = zext nneg i16 %i to i32
  %q0 = getelementptr inbounds nuw i8, ptr @bytes, i32 %w
  %v = load i8, ptr %q0
  %x = zext i8 %v to i16
  %q = getelementptr inbounds nuw i16, ptr @a, i32 %w
  store i16 %x, ptr %q
  %i.next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %i.next, 200
  br i1 %done, label %exit, label %loop
exit:
  ret void
}


; An index that may be negative (programs do read a[-1]) keeps its sign.
; CHECK-LABEL: define {{.*}}@maybeBefore(
; CHECK: loop:
; CHECK: sext i16 {{.*}} to i32
; CHECK: ret i16
define i16 @maybeBefore(i16 noundef %from) {
entry:
  br label %loop
loop:
  %i = phi i16 [ %from, %entry ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s.next, %loop ]
  %w = sext i16 %i to i32
  %q = getelementptr inbounds i8, ptr @bytes, i32 %w
  %v = load i8, ptr %q
  %x = zext i8 %v to i16
  %s.next = add i16 %s, %x
  %i.next = add nsw i16 %i, 1
  %more = icmp slt i16 %i, 90
  br i1 %more, label %loop, label %exit
exit:
  ret i16 %s.next
}


; 16 bits do not reach all of @big.
; CHECK-LABEL: define {{.*}}@tooBig(
; CHECK: loop:
; CHECK-NOT: i8, ptr @big, i32 {{%.*}}
; CHECK: ret void
define void @tooBig(i32 noundef %step) {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  %q = getelementptr inbounds i8, ptr @big, i32 %i
  store i8 1, ptr %q
  %i.next = add nuw nsw i32 %i, 1
  %done = icmp eq i32 %i.next, 70000
  br i1 %done, label %exit, label %loop
exit:
  ret void
}


; Pointers an outer loop moves share an index: they stand still in the inner.
; CHECK-LABEL: define {{.*}}@rows(
; CHECK: inner:
; CHECK-NOT: phi ptr
; CHECK: %unlsr.y = phi i16
; CHECK-NOT: phi ptr
; CHECK: ret void
; ASM-LABEL: rows:
; ASM: tay
; ASM: lda [{{.*}}], y
; ASM: sta [{{.*}}], y
define void @rows(ptr noundef %to, ptr noundef %from, i16 noundef %n) {
entry:
  br label %outer
outer:
  %d = phi ptr [ %to, %entry ], [ %d.next, %latch ]
  %s = phi ptr [ %from, %entry ], [ %s.next, %latch ]
  %r = phi i16 [ %n, %entry ], [ %r.next, %latch ]
  br label %inner
inner:
  %x = phi i16 [ 0, %outer ], [ %x.next, %inner ]
  %w = zext nneg i16 %x to i32
  %sp = getelementptr inbounds nuw i8, ptr %s, i32 %w
  %v = load i8, ptr %sp
  %dp = getelementptr inbounds nuw i8, ptr %d, i32 %w
  store i8 %v, ptr %dp
  %x.next = add nuw nsw i16 %x, 1
  %end = icmp eq i16 %x.next, 16
  br i1 %end, label %latch, label %inner
latch:
  %d.next = getelementptr inbounds i8, ptr %d, i32 160
  %s.next = getelementptr inbounds i8, ptr %s, i32 16
  %r.next = add i16 %r, -1
  %done = icmp eq i16 %r.next, 0
  br i1 %done, label %exit, label %outer
exit:
  ret void
}


; Arguments, in a loop without calls: they walk.
; CHECK-LABEL: define {{.*}}@arguments(
; CHECK: loop:
; CHECK: phi ptr
; CHECK: phi ptr
; CHECK: ret void
define void @arguments(ptr noundef %d, ptr noundef %s) {
entry:
  br label %loop
loop:
  %x = phi i16 [ 0, %entry ], [ %x.next, %loop ]
  %w = zext nneg i16 %x to i32
  %sp = getelementptr inbounds nuw i8, ptr %s, i32 %w
  %v = load i8, ptr %sp
  %dp = getelementptr inbounds nuw i8, ptr %d, i32 %w
  store i8 %v, ptr %dp
  %x.next = add nuw nsw i16 %x, 1
  %end = icmp eq i16 %x.next, 160
  br i1 %end, label %exit, label %loop
exit:
  ret void
}
