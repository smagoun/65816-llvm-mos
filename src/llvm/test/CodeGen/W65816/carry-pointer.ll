; RUN: llc -mtriple=w65816 -O2 -print-after=w65816-carry-pointer -o /dev/null < %s 2>&1 | FileCheck %s
;
; An index that goes round nested loops takes the address of its element with
; it, so the inner loop need not work it out each time it starts.  Not if a
; step may wrap, and not if the outer loop brings in a new index.

target triple = "w65816"

; CHECK-LABEL: define i16 @nest(
; CHECK:       outer:
; CHECK:         %i.ptr = phi ptr
; CHECK:       inner:
; CHECK:         %j.ptr = phi ptr [ %i.ptr, %outer ], [ [[N:%.*]], %inner ]
; CHECK-NOT:     sext
; CHECK:         load i16, ptr %j.ptr
; CHECK:         [[N]] = getelementptr i8, ptr %j.ptr, i32 2
; CHECK:       latch:
; CHECK:         getelementptr i8, ptr %j.ptr, i32 4
; CHECK:       ret i16
define i16 @nest(ptr %v, i16 %lo, i16 %hi, i16 %p) {
entry:
  br label %outer
outer:
  %i = phi i16 [ %lo, %entry ], [ %i.next, %latch ]
  br label %inner
inner:
  %j = phi i16 [ %i, %outer ], [ %j.next, %inner ]
  %x = sext i16 %j to i32
  %a = getelementptr i16, ptr %v, i32 %x
  %e = load i16, ptr %a
  %j.next = add nsw i16 %j, 1
  %c = icmp slt i16 %e, %p
  br i1 %c, label %inner, label %latch
latch:
  %i.next = add nsw i16 %j, 2
  %d = icmp slt i16 %i.next, %hi
  br i1 %d, label %outer, label %done
done:
  ret i16 %j
}

; CHECK-LABEL: define i16 @wraps(
; CHECK-NOT:     phi ptr
; CHECK:       ret i16
define i16 @wraps(ptr %v, i16 %lo, i16 %hi, i16 %p) {
entry:
  br label %outer
outer:
  %i = phi i16 [ %lo, %entry ], [ %i.next, %latch ]
  br label %inner
inner:
  %j = phi i16 [ %i, %outer ], [ %j.next, %inner ]
  %x = sext i16 %j to i32
  %a = getelementptr i16, ptr %v, i32 %x
  %e = load i16, ptr %a
  %j.next = add i16 %j, 1
  %c = icmp slt i16 %e, %p
  br i1 %c, label %inner, label %latch
latch:
  %i.next = add i16 %j, 2
  %d = icmp slt i16 %i.next, %hi
  br i1 %d, label %outer, label %done
done:
  ret i16 %j
}

; CHECK-LABEL: define i16 @fresh(
; CHECK-NOT:     phi ptr
; CHECK:       ret i16
define i16 @fresh(ptr %v, i16 %lo, i16 %hi, i16 %p) {
entry:
  br label %outer
outer:
  %i = phi i16 [ %lo, %entry ], [ %i.next, %latch ]
  br label %inner
inner:
  %j = phi i16 [ %i, %outer ], [ %j.next, %inner ]
  %x = sext i16 %j to i32
  %a = getelementptr i16, ptr %v, i32 %x
  %e = load i16, ptr %a
  %j.next = add nsw i16 %j, 1
  %c = icmp slt i16 %e, %p
  br i1 %c, label %inner, label %latch
latch:
  %i.next = load volatile i16, ptr %v
  %d = icmp slt i16 %i.next, %hi
  br i1 %d, label %outer, label %done
done:
  ret i16 %j
}
