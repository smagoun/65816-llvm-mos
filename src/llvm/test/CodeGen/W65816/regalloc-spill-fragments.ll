; Compiles at all.  Spilling one live range broke up another, and the greedy
; allocator took the pieces for spill code, which it never spills.  One of them
; was live over several blocks: "ran out of registers during register
; allocation".  See patches/0011-regalloc-single-register-class.patch.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 -regalloc=basic < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

@.str = private unnamed_addr constant [17 x i8] c"0123456789ABCDEF\00", align 1
@.str.1 = private unnamed_addr constant [17 x i8] c"0123456789abcdef\00", align 1

; CHECK-LABEL: f:
; CHECK:       rtl
define ptr @f(ptr noundef writeonly captures(ret: address, provenance) %buffer, i64 noundef %value, i8 noundef signext %type) {
entry:
  switch i8 %type, label %sw.epilog [
    i8 117, label %if.end
    i8 88, label %if.else
    i8 111, label %if.else
    i8 120, label %if.else
  ]

if.else:                                          ; preds = %entry, %entry, %entry
  br label %if.end

if.end:                                           ; preds = %entry, %if.else
  %base.0 = phi i16 [ 16, %if.else ], [ 10, %entry ]
  %cmp6 = icmp eq i8 %type, 88
  %conv13 = zext nneg i16 %base.0 to i64
  %.str..str.1 = select i1 %cmp6, ptr @.str, ptr @.str.1
  br label %while.body

while.body:                                       ; preds = %while.body, %if.end
  %i.040 = phi i16 [ 127, %if.end ], [ %i.1, %while.body ]
  %value.addr.039 = phi i64 [ %value, %if.end ], [ %div, %while.body ]
  %value.addr.039.frozen = freeze i64 %value.addr.039
  %div = udiv i64 %value.addr.039.frozen, %conv13
  %0 = mul i64 %div, %conv13
  %rem.decomposed = sub i64 %value.addr.039.frozen, %0
  %idxprom = trunc nuw nsw i64 %rem.decomposed to i32
  %idxprom10 = zext nneg i16 %i.040 to i32
  %arrayidx11 = getelementptr inbounds nuw i8, ptr %buffer, i32 %idxprom10
  %arrayidx16 = getelementptr inbounds nuw i8, ptr %.str..str.1, i32 %idxprom
  %1 = load i8, ptr %arrayidx16, align 1
  store i8 %1, ptr %arrayidx11, align 1
  %i.1 = add nsw i16 %i.040, -1
  %cmp22 = icmp uge i64 %value.addr.039, %conv13
  %cmp3 = icmp sgt i16 %i.040, 0
  %or.cond = and i1 %cmp22, %cmp3
  br i1 %or.cond, label %while.body, label %sw.epilog

sw.epilog:                                        ; preds = %while.body, %entry
  %i.2 = phi i16 [ 127, %entry ], [ %i.1, %while.body ]
  %2 = sext i16 %i.2 to i32
  %3 = getelementptr i8, ptr %buffer, i32 %2
  %arrayidx27 = getelementptr i8, ptr %3, i32 1
  ret ptr %arrayidx27
}
