; Pin: a call that can return twice (setjmp) clobbers IMG8..IMG15
; ($C0..$CE).  The longjmp that comes back through it skips the returns
; that give each caller its IMG8..15 words back, so the function calling
; setjmp keeps no value of its own in them across the call and saves and
; restores all eight for its caller (W65816ImgCalleeSave sees the defs).
; tests/regress/setjmpImgSave.c is the run-time check.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

@jb = dso_local global [8 x i8] zeroinitializer, align 1

declare i16 @setjmp(ptr) returns_twice
declare void @work(ptr, ptr)

define i16 @guard(ptr %p, ptr %q) {
; CHECK-LABEL: guard:
; CHECK:       lda 0xc0
; CHECK:       lda 0xc2
; CHECK:       lda 0xc4
; CHECK:       lda 0xc6
; CHECK:       lda 0xc8
; CHECK:       lda 0xca
; CHECK:       lda 0xcc
; CHECK:       lda 0xce
; CHECK:       jsl setjmp
; CHECK:       sta 0xce
; CHECK:       rtl
entry:
  %r = call i16 @setjmp(ptr @jb)
  %z = icmp eq i16 %r, 0
  br i1 %z, label %body, label %out
body:
  call void @work(ptr %p, ptr %q)
  br label %out
out:
  %v = phi i16 [ 0, %body ], [ 1, %entry ]
  ret i16 %v
}
