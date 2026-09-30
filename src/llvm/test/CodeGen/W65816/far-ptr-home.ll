; Pin: in a leaf function W65816StackRelToImg puts each far pointer's low
; and bank words in adjacent IMG direct-page words, and bumps an i32 high
; half there too (INC_HI_IF_CARRY_DP), so W65816FarPtrStageReuse reads and
; writes through the pointers in place: no $E0 / $E2 staging in the loop.
; JoeyLib's old sfxCopyUnsigned loop (the refCopy of the IIgs sfx probe):
; ~30 of its ~166 cycles a byte were the two pointers' restaging.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define void @refCopy(ptr %dst, ptr %src, i32 %length) {
; CHECK-LABEL: refCopy:
; CHECK:       .LBB0_{{[0-9]+}}: ; %for.body
; CHECK-NOT:   0xe0
; CHECK-NOT:   0xe2
; CHECK:       inc 0x[[SRCLO:d[0-9a-f]]]
; CHECK-NEXT:  bne
; CHECK-NEXT:  inc 0x[[SRCHI:d[0-9a-f]]]
; CHECK-NOT:   0xe0
; CHECK:       sta [0x[[DSTLO:d[0-9a-f]]]], y
; CHECK:       inc 0x[[DSTLO]]
; CHECK-NEXT:  bne
; CHECK-NOT:   0xe0
; CHECK:       lda [0x[[SRCLO]]], y
; CHECK:       rtl
entry:
  %cmp10.not = icmp eq i32 %length, 0
  br i1 %cmp10.not, label %for.end, label %for.body

for.body:
  %i.011 = phi i32 [ %inc, %for.body ], [ 0, %entry ]
  %arrayidx = getelementptr inbounds nuw i8, ptr %src, i32 %i.011
  %0 = load i8, ptr %arrayidx, align 1
  %1 = xor i8 %0, -128
  %cmp3 = icmp eq i8 %0, -128
  %spec.store.select = select i1 %cmp3, i8 1, i8 %1
  %arrayidx5 = getelementptr inbounds nuw i8, ptr %dst, i32 %i.011
  store i8 %spec.store.select, ptr %arrayidx5, align 1
  %inc = add nuw i32 %i.011, 1
  %cmp = icmp ult i32 %inc, %length
  br i1 %cmp, label %for.body, label %for.end

for.end:
  ret void
}
