; Pin: the soft-float compare helpers (__ltsf2, __gedf2, ...) return C int,
; 16 bits on this target, in A.  The test of their result must read A.
; With LLVM's default i32 compare-libcall type, `a < b` compiled to
; `jsl __ltsf2 ; ply ; ply ; txa ; eor #0x8000 ; ...`: the sign of X, the
; high half of an i32 return, which the helper never sets.  Every ordered
; float and double compare answered with whatever X held.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

define i16 @flt(float %a, float %b) {
; CHECK-LABEL: flt:
; CHECK:       jsl __ltsf2
; CHECK-NOT:   txa
; CHECK:       rtl
  %c = fcmp olt float %a, %b
  %r = zext i1 %c to i16
  ret i16 %r
}

define i16 @dge(double %a, double %b) {
; CHECK-LABEL: dge:
; CHECK:       jsl __gedf2
; CHECK-NOT:   txa
; CHECK:       rtl
  %c = fcmp oge double %a, %b
  %r = zext i1 %c to i16
  ret i16 %r
}

declare void @sink()

define void @dlt_branch(double %a, double %b) {
; CHECK-LABEL: dlt_branch:
; CHECK:       jsl __ltdf2
; CHECK-NOT:   txa
; CHECK:       jsl sink
  %c = fcmp olt double %a, %b
  br i1 %c, label %t, label %f
t:
  call void @sink()
  br label %f
f:
  ret void
}
