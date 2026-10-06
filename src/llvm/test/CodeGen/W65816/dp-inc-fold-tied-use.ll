; Pin: StackRelToImg folds `lda dp ; inc a ; sta dp` into `inc dp` only when
; nothing reads A after the store.  Its A-liveness scan checked an
; instruction's def of A before its use, so a tied op that reads and
; writes A (`$a = ANDi16imm $a, 511`) counted as overwriting it, and a ring
; index's `head = (head + 1) & 511` became `inc dp ; and #0x1ff ; sta dp`,
; masking whatever A held (the byte just copied).  JoeyLib's IIgs serial
; read returned that garbage as its new head and never caught up with the
; tail: SERLOSS hung in its read loop (verify-iigs-serial-loss, scc).  The
; Phase 11 STZ peephole's scan had the same order.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"
target triple = "w65816"

@gHead = external global i16, align 2
@gTail = external global i16, align 2
@gRing = external global [512 x i8], align 1
@gRead = external global i16, align 2

; CHECK-LABEL: rd:
; CHECK:       inc a
; CHECK-NEXT:  and #0x1ff
; CHECK-NEXT:  sta 0x[[HEAD:[0-9a-f]+]]
define i16 @rd(ptr %buf, i16 zeroext %max) {
entry:
  %0 = load volatile i16, ptr @gHead, align 2
  %1 = load volatile i16, ptr @gTail, align 2
  %cmp12 = icmp ne i16 %max, 0
  %cmp113 = icmp ne i16 %0, %1
  %2 = select i1 %cmp12, i1 %cmp113, i1 false
  br i1 %2, label %for.body, label %for.end

for.body:
  %n.015 = phi i16 [ %inc, %for.body ], [ 0, %entry ]
  %head.014 = phi i16 [ %and, %for.body ], [ %0, %entry ]
  %idxprom = zext i16 %head.014 to i32
  %arrayidx = getelementptr inbounds nuw i8, ptr @gRing, i32 %idxprom
  %3 = load i8, ptr %arrayidx, align 1
  %idxprom2 = zext i16 %n.015 to i32
  %arrayidx3 = getelementptr inbounds nuw i8, ptr %buf, i32 %idxprom2
  store i8 %3, ptr %arrayidx3, align 1
  %add = add i16 %head.014, 1
  %and = and i16 %add, 511
  %inc = add nuw i16 %n.015, 1
  %cmp = icmp ult i16 %inc, %max
  %cmp1 = icmp ne i16 %and, %1
  %4 = select i1 %cmp, i1 %cmp1, i1 false
  br i1 %4, label %for.body, label %for.end

for.end:
  %head.0.lcssa = phi i16 [ %0, %entry ], [ %and, %for.body ]
  %n.0.lcssa = phi i16 [ 0, %entry ], [ %inc, %for.body ]
  store volatile i16 %head.0.lcssa, ptr @gHead, align 2
  %5 = load volatile i16, ptr @gRead, align 2
  %add4 = add i16 %5, %n.0.lcssa
  store volatile i16 %add4, ptr @gRead, align 2
  ret i16 %n.0.lcssa
}
