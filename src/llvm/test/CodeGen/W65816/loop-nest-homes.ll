; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
;
; The partition loop of a quicksort, in a function that calls itself.  Its
; two scan loops hand their pointers to each other, so the loop around them
; keeps those in the direct page ("homes" for a loop nest), and:
;   - the scanned value is kept straight from A, not by way of X;
;   - the sign of EOR #$8000 feeds the branch with no CMP #0 between.

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"
target triple = "w65816"

; CHECK-LABEL: qs:
; CHECK:       .LBB0_2:
; CHECK-NOT:   sta 0xe0
; CHECK:       .LBB0_3:
; CHECK:       lda [0x[[#%x,P:]]], y
; CHECK-NOT:   tax
; CHECK-NOT:   txa
; CHECK:       sbc
; CHECK-NEXT:  bvc
; CHECK-NEXT:  eor #0x8000
; CHECK-NEXT:  .Ltmp
; CHECK-NEXT:  bmi .LBB0_3
; CHECK-NOT:   sta 0xe0
; CHECK:       sta [0x[[#P]]], y
; CHECK-NOT:   sta 0xe0
; CHECK:       .LBB0_9:
define dso_local void @qs(ptr noundef captures(none) %0, i16 noundef %1, i16 noundef %2) local_unnamed_addr {
  br label %4

4:                                                ; preds = %38, %3
  %5 = phi i16 [ %1, %3 ], [ %33, %38 ]
  %6 = add nsw i16 %5, %2
  %7 = sdiv i16 %6, 2
  %8 = sext i16 %7 to i32
  %9 = getelementptr inbounds [2 x i8], ptr %0, i32 %8
  %10 = load i16, ptr %9, align 2
  br label %11

11:                                               ; preds = %31, %4
  %12 = phi i16 [ %2, %4 ], [ %32, %31 ]
  %13 = phi i16 [ %5, %4 ], [ %33, %31 ]
  br label %14

14:                                               ; preds = %14, %11
  %15 = phi i16 [ %13, %11 ], [ %20, %14 ]
  %16 = sext i16 %15 to i32
  %17 = getelementptr inbounds [2 x i8], ptr %0, i32 %16
  %18 = load i16, ptr %17, align 2
  %19 = icmp slt i16 %18, %10
  %20 = add nsw i16 %15, 1
  br i1 %19, label %14, label %21

21:                                               ; preds = %14, %21
  %22 = phi i16 [ %27, %21 ], [ %12, %14 ]
  %23 = sext i16 %22 to i32
  %24 = getelementptr inbounds [2 x i8], ptr %0, i32 %23
  %25 = load i16, ptr %24, align 2
  %26 = icmp sgt i16 %25, %10
  %27 = add nsw i16 %22, -1
  br i1 %26, label %21, label %28

28:                                               ; preds = %21
  %29 = icmp sgt i16 %15, %22
  br i1 %29, label %31, label %30

30:                                               ; preds = %28
  store i16 %25, ptr %17, align 2
  store i16 %18, ptr %24, align 2
  br label %31

31:                                               ; preds = %28, %30
  %32 = phi i16 [ %27, %30 ], [ %22, %28 ]
  %33 = phi i16 [ %20, %30 ], [ %15, %28 ]
  %34 = icmp sgt i16 %33, %32
  br i1 %34, label %35, label %11

35:                                               ; preds = %31
  %36 = icmp slt i16 %5, %32
  br i1 %36, label %37, label %38

37:                                               ; preds = %35
  tail call void @qs(ptr noundef nonnull %0, i16 noundef %5, i16 noundef %32)
  br label %38

38:                                               ; preds = %37, %35
  %39 = icmp slt i16 %33, %2
  br i1 %39, label %4, label %40

40:                                               ; preds = %38
  ret void
}
