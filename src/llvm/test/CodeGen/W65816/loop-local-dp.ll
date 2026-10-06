; Pin: in a function that makes calls (so W65816StackRelToImg cannot move
; slots into the direct page for the whole function), an innermost loop
; that makes none still gets its far pointer and hot slots in free IMG
; words for its duration: copied in at the end of the preheader, back at
; the start of the exit.  The pointer then goes through [dp],Y in place
; (W65816FarPtrStageReuse) and its bump is `inc lo ; bne ; inc hi`.
; JoeyLib's sfx probe inlines its reference copy loop into main, which
; calls: before this the loop restaged both pointers into $E0 / $E2 for
; every byte.
;
; walk:       calls before and after the loop: promoted.
; call_in_loop: the loop calls: no loop home (still staged through $E0)
;   -- the pointer takes an IMG8..15 home for the whole function instead
;   (callee-saved-homes.ll), so the pin needs that switched off.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_CALLEE_SAVED_HOMES=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=NOSWAP

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

declare void @ext()
declare void @use(i16)

define i16 @walk(ptr %p, i16 %n) {
; CHECK-LABEL: walk:
; CHECK:       jsl ext
; CHECK:       [[LOOP:.LBB[0-9_]+]]: ; %loop
; CHECK-NOT:   0xe0
; CHECK-NOT:   jsl
; CHECK:       lda [0x{{d[0-9a-f]}}], y
; CHECK-NOT:   0xe0
; CHECK:       inc 0x{{d[0-9a-f]}}
; CHECK-NEXT:  bne
; CHECK-NEXT:  inc 0x{{d[0-9a-f]}}
; CHECK:       bne [[LOOP]]
; CHECK:       jsl ext
entry:
  call void @ext()
  br label %loop
loop:
  %q = phi ptr [ %p, %entry ], [ %q1, %loop ]
  %i = phi i16 [ %n, %entry ], [ %i1, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s1, %loop ]
  %c = load i8, ptr %q, align 1
  %cw = zext i8 %c to i16
  %s1 = add i16 %s, %cw
  %q1 = getelementptr inbounds i8, ptr %q, i32 1
  %i1 = add i16 %i, -1
  %done = icmp eq i16 %i1, 0
  br i1 %done, label %exit, label %loop
exit:
  call void @ext()
  ret i16 %s1
}

define void @call_in_loop(ptr %p, i16 %n) {
; CHECK-LABEL: call_in_loop:
; CHECK:       lda [0xc0], y
; CHECK:       jsl use
; NOSWAP-LABEL: call_in_loop:
; NOSWAP:       sta 0xe0
; NOSWAP:       lda [0xe0], y
; NOSWAP:       jsl use
entry:
  br label %loop
loop:
  %q = phi ptr [ %p, %entry ], [ %q1, %loop ]
  %i = phi i16 [ %n, %entry ], [ %i1, %loop ]
  %c = load i8, ptr %q, align 1
  %cw = zext i8 %c to i16
  call void @use(i16 %cw)
  %q1 = getelementptr inbounds i8, ptr %q, i32 1
  %i1 = add i16 %i, -1
  %done = icmp eq i16 %i1, 0
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
