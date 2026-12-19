; Pin: a function that takes a stack address (here a local buffer handed to
; @use) still gets its loops' DP homes.  W65816StackRelToImg's loop homes
; are stack-relative slots, and no pointer can reach one: a stack-relative
; access only names an i16 frame index (spill slot, named stack argument,
; backend slot), while an alloca is an i32 frame index reached through
; [dp],Y.  promoteLoopLocal once looked for ADDframe to treat "address
; taken" specially; PEI has expanded it to TSC ; CLC ; ADC by then, so the
; test never fired.  It was deleted rather than matched: forcing a home's
; copy-out whenever the function takes a stack address dropped 34 of the
; corpus's 243 loop promotions, and none of the 116 promotions in such
; functions puts a home in an alloca (all 1449 of their LEAs land in an
; alloca or the va_list area).
;
; fmt: the digit loop keeps `p` (a far pointer into buf) in a DP pair and
; stores through it in place; buf itself is only ever written through it.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

@digits = private unnamed_addr constant [17 x i8] c"0123456789abcdef\00", align 1

declare void @use(ptr, i16)

define i16 @fmt(i16 %v, i16 %base, i16 %pad) {
; CHECK-LABEL: fmt:
; CHECK:       tcs
; CHECK:       tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0x{{[0-9a-f]+}}
; CHECK:       sta 0x[[HI:d[0-9a-f]]]
; CHECK:       sta 0x[[LO:d[0-9a-f]]]
; CHECK:       [[DIGITS:.LBB[0-9_]+]]: ; %do.body
; CHECK-NOT:   0xe0
; CHECK:       sta [0x[[LO]]], y
; CHECK-NOT:   0xe0
; CHECK:       dec 0x[[HI]]
; CHECK:       [[PAD:.LBB[0-9_]+]]: ; %while.body
; CHECK:       lda #0x20
; CHECK-NEXT:  sep #0x20
; CHECK-NEXT:  sta [0x[[LO]]], y
; CHECK:       bne [[PAD]]
; CHECK:       jsl use
entry:
  %buf = alloca [16 x i8], align 1
  %end = getelementptr inbounds nuw i8, ptr %buf, i32 16
  br label %do.body

do.body:
  %x = phi i16 [ %v, %entry ], [ %div, %do.body ]
  %p = phi ptr [ %end, %entry ], [ %p1, %do.body ]
  %n = phi i16 [ 0, %entry ], [ %n1, %do.body ]
  %div = udiv i16 %x, %base
  %m = mul i16 %div, %base
  %rem = sub i16 %x, %m
  %idx = zext i16 %rem to i32
  %dp = getelementptr inbounds nuw i8, ptr @digits, i32 %idx
  %d = load i8, ptr %dp, align 1
  %p1 = getelementptr inbounds i8, ptr %p, i32 -1
  store i8 %d, ptr %p1, align 1
  %n1 = add nuw nsw i16 %n, 1
  %last = icmp ugt i16 %base, %x
  br i1 %last, label %while.cond, label %do.body

while.cond:
  %short = icmp slt i16 %n1, %pad
  br i1 %short, label %while.body, label %while.end

while.body:
  %n2 = phi i16 [ %n3, %while.body ], [ %n1, %while.cond ]
  %q = phi ptr [ %q1, %while.body ], [ %p1, %while.cond ]
  %q1 = getelementptr inbounds i8, ptr %q, i32 -1
  store i8 32, ptr %q1, align 1
  %n3 = add nuw nsw i16 %n2, 1
  %done = icmp eq i16 %n3, %pad
  br i1 %done, label %while.end, label %while.body

while.end:
  %pe = phi ptr [ %p1, %while.cond ], [ %q1, %while.body ]
  %ne = phi i16 [ %n1, %while.cond ], [ %pad, %while.body ]
  call void @use(ptr nonnull %pe, i16 %ne)
  ret i16 %ne
}
