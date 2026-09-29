; Pin: W65816CmpPrepare.
;
; 1. A loop test against a constant uses the incremented counter:
;    instcombine's `i < N-1` (on the old i, with i+1 also live) becomes
;    `i+1 < N`, when ScalarEvolution shows i+1 cannot wrap.  In the asm the
;    counter is incremented in place and compared with N (0x1fec = 8172),
;    not copied to a second pair and compared with N-1.
; 2. An i32 or pointer == / != feeding a branch is split into per-half i16
;    compares joined by or / and, which SelectionDAGBuilder emits as one
;    branch per half.  Against a constant with a zero half, or when the
;    result is a value rather than a branch, the compare stays whole.
;
; RUN: llc -mtriple=w65816 -O2 -print-after=w65816-cmp-prepare -o /dev/null < %s 2>&1 | FileCheck %s --check-prefix=IR
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

@gSink = global i16 0

; for (u32 i = 0; i < 8172; i++) dst[i] = src[i];  (clang -O2 IR)
define void @postinc_ult(ptr %dst, ptr %src) {
; IR-LABEL: define void @postinc_ult
; IR:       %inc = add nuw nsw i32 %i, 1
; IR:       icmp ult i32 %inc, 8172
; CHECK-LABEL: postinc_ult:
; CHECK:       inc 0x{{[0-9a-f]+}}
; CHECK:       cmp #0x1fec
; CHECK-NEXT:  lda
; CHECK-NEXT:  sbc #0x0
; CHECK-NOT:   cmp #0x1feb
; CHECK:       rtl
entry:
  br label %body
body:
  %i = phi i32 [ 0, %entry ], [ %inc, %body ]
  %s = getelementptr inbounds nuw i8, ptr %src, i32 %i
  %v = load i8, ptr %s, align 1
  %d = getelementptr inbounds nuw i8, ptr %dst, i32 %i
  store i8 %v, ptr %d, align 1
  %inc = add nuw nsw i32 %i, 1
  %c = icmp samesign ult i32 %i, 8171
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; for (s32 i = s; i < 100; i++) dst[i] = 7;  The start is unknown, so the
; counter's range includes SMAX; ScalarEvolution proves i < SMAX by
; induction (s < 100 on entry, the back edge only while i < 99).
define void @postinc_slt(ptr %dst, i32 %s) {
; IR-LABEL: define void @postinc_slt
; IR:       icmp slt i32 %inc, 100
entry:
  %g = icmp slt i32 %s, 100
  br i1 %g, label %body, label %exit
body:
  %i = phi i32 [ %inc, %body ], [ %s, %entry ]
  %d = getelementptr inbounds i8, ptr %dst, i32 %i
  store i8 7, ptr %d, align 1
  %inc = add nsw i32 %i, 1
  %c = icmp slt i32 %i, 99
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; Nothing bounds x, so x+1 may wrap: the compare stays on x.
define i16 @no_range(i32 %x) {
; IR-LABEL: define i16 @no_range
; IR:       icmp ult i32 %x, 100
entry:
  %inc = add i32 %x, 1
  %t = trunc i32 %inc to i16
  store volatile i16 %t, ptr @gSink
  %c = icmp ult i32 %x, 100
  %r = zext i1 %c to i16
  ret i16 %r
}

define void @split_ne(i32 %a, i32 %b) {
; IR-LABEL: define void @split_ne
; IR:       icmp ne i16
; IR:       icmp ne i16
; IR:       or i1
; CHECK-LABEL: split_ne:
; CHECK:       cmp 0x4, s
; CHECK-NEXT:  bne [[T:.LBB[0-9_]+]]
; CHECK:       lda 0xd0
; CHECK-NEXT:  cmp 0x6, s
; CHECK-NEXT:  bne [[T]]
; CHECK-NOT:   eor
; CHECK:       rtl
entry:
  %c = icmp ne i32 %a, %b
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @gSink
  ret void
f:
  ret void
}

define void @split_ptr_eq(ptr %p, ptr %q) {
; IR-LABEL: define void @split_ptr_eq
; IR:       ptrtoint ptr %p to i32
; IR:       icmp eq i16
; IR:       icmp eq i16
; IR:       and i1
entry:
  %c = icmp eq ptr %p, %q
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @gSink
  ret void
f:
  ret void
}

; A zero high half: `lda lo ; eor #5 ; ora hi` is already as cheap.
define void @keep_zero_half(i32 %a) {
; IR-LABEL: define void @keep_zero_half
; IR:       icmp ne i32 %a, 5
entry:
  %c = icmp ne i32 %a, 5
  br i1 %c, label %t, label %f
t:
  store volatile i16 1, ptr @gSink
  ret void
f:
  ret void
}

define i16 @keep_value(i32 %a, i32 %b) {
; IR-LABEL: define i16 @keep_value
; IR:       icmp eq i32 %a, %b
entry:
  %c = icmp eq i32 %a, %b
  %r = zext i1 %c to i16
  ret i16 %r
}
