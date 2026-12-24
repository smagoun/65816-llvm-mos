; Pin: a far pointer kept in two stack slots across calls gets a home in
; two IMG8..15 words ($C0..$CE survive calls), so W65816FarPtrStageReuse
; addresses it in place (`lda [0xc2], y`) instead of staging it into
; $E0/$E2 before every access.  The function keeps its caller's words:
; the entry SWAPS each slot with its word, every return swaps back.
; Taken only where it pays on every path, or where it pays well on
; average and some on every path: a zero-trip guard in front of the loop
; leaves the pointers on the stack.  A function that takes a stack
; address keeps them there too.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_CALLEE_SAVED_HOMES=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

declare void @ext(i16)
declare void @sink(ptr)

; q and r (stack arguments) swap with $C2/$C4 and $C6/$C8 after the
; frame is made, A kept; the loop reads them in place; the return swaps
; the caller's words back before the frame goes.
define void @walk(ptr %p, ptr %q, ptr %r, i16 %n) {
; CHECK-LABEL: walk:
; CHECK:       tcs
; CHECK-NEXT:  pha
; CHECK-NEXT:  lda 0xc2
; CHECK-NEXT:  pha
; CHECK-NEXT:  lda 0x14, s
; CHECK-NEXT:  sta 0xc2
; CHECK-NEXT:  pla
; CHECK-NEXT:  sta 0x12, s
; CHECK:       lda 0xc8
; CHECK-NEXT:  pha
; CHECK-NEXT:  lda 0x1a, s
; CHECK-NEXT:  sta 0xc8
; CHECK-NEXT:  pla
; CHECK-NEXT:  sta 0x18, s
; CHECK-NEXT:  pla
; CHECK:       jsl ext
; CHECK-NEXT:  ldy #0x2
; CHECK-NEXT:  lda [0xc2], y
; CHECK:       lda [0xc6], y
; CHECK:       lda 0x12, s
; CHECK-NEXT:  sta 0xc2
; CHECK:       lda 0x18, s
; CHECK-NEXT:  sta 0xc8
; CHECK-NEXT:  pla
; CHECK-NEXT:  tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xc
; CHECK-NEXT:  tcs
; CHECK-NEXT:  rtl
; OFF-LABEL:   walk:
; OFF-NOT:     lda [0xc2], y
; OFF:         rtl
entry:
  br label %loop

loop:
  %i = phi i16 [ 0, %entry ], [ %i1, %loop ]
  %a = load i16, ptr %p, align 2
  call void @ext(i16 %a)
  %qb = getelementptr inbounds i16, ptr %q, i32 1
  %b = load i16, ptr %qb, align 2
  %b1 = add i16 %b, %i
  store i16 %b1, ptr %qb, align 2
  %rc = getelementptr inbounds i16, ptr %r, i32 2
  %cc = load i16, ptr %rc, align 2
  %c1 = xor i16 %cc, %b1
  store i16 %c1, ptr %rc, align 2
  %pc = getelementptr inbounds i16, ptr %p, i32 2
  store i16 %c1, ptr %pc, align 2
  %i1 = add i16 %i, 1
  %e = icmp eq i16 %i1, %n
  br i1 %e, label %done, label %loop

done:
  ret void
}

; An i64 comes back in Y too, so the frame goes with A kept in $E0.  The
; caller's words are swapped back ahead of that, while their slots are there.
define i64 @walk64(ptr %p, ptr %q, ptr %r, i16 %n) {
; CHECK-LABEL: walk64:
; CHECK:       jsl ext
; CHECK:       lda [0xc{{[0-9a-f]}}], y
; CHECK:       lda 0x18, s
; CHECK-NEXT:  sta 0xc8
; CHECK-NEXT:  pla
; CHECK-NEXT:  sta 0xe0
; CHECK-NEXT:  tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc
; CHECK-NEXT:  tcs
; CHECK-NEXT:  lda 0xe0
; CHECK-NEXT:  rtl
entry:
  br label %loop

loop:
  %i = phi i16 [ 0, %entry ], [ %i1, %loop ]
  %a = load i16, ptr %p, align 2
  call void @ext(i16 %a)
  %qb = getelementptr inbounds i16, ptr %q, i32 1
  %b = load i16, ptr %qb, align 2
  %b1 = add i16 %b, %i
  store i16 %b1, ptr %qb, align 2
  %rc = getelementptr inbounds i16, ptr %r, i32 2
  %cc = load i16, ptr %rc, align 2
  %c1 = xor i16 %cc, %b1
  store i16 %c1, ptr %rc, align 2
  %pc = getelementptr inbounds i16, ptr %p, i32 2
  store i16 %c1, ptr %pc, align 2
  %i1 = add i16 %i, 1
  %e = icmp eq i16 %i1, %n
  br i1 %e, label %done, label %loop

done:
  %w = sext i16 %c1 to i64
  ret i64 %w
}

; The same loop behind a zero-trip guard: the call that skips it would
; pay for the swaps and save nothing.
define void @guarded(ptr %p, ptr %q, ptr %r, i16 %n) {
; CHECK-LABEL: guarded:
; CHECK-NOT:   lda [0xc2], y
; CHECK:       rtl
entry:
  %c0 = icmp sgt i16 %n, 0
  br i1 %c0, label %loop, label %done

loop:
  %i = phi i16 [ 0, %entry ], [ %i1, %loop ]
  %a = load i16, ptr %p, align 2
  call void @ext(i16 %a)
  %qb = getelementptr inbounds i16, ptr %q, i32 1
  %b = load i16, ptr %qb, align 2
  %b1 = add i16 %b, %i
  store i16 %b1, ptr %qb, align 2
  %rc = getelementptr inbounds i16, ptr %r, i32 2
  %cc = load i16, ptr %rc, align 2
  %c1 = xor i16 %cc, %b1
  store i16 %c1, ptr %rc, align 2
  %pc = getelementptr inbounds i16, ptr %p, i32 2
  store i16 %c1, ptr %pc, align 2
  %i1 = add i16 %i, 1
  %e = icmp eq i16 %i1, %n
  br i1 %e, label %done, label %loop

done:
  ret void
}

; A stack address handed out: the callee may read or write any slot.
define void @addrTaken(ptr %p, ptr %q, ptr %r, i16 %n) {
; CHECK-LABEL: addrTaken:
; CHECK-NOT:   lda [0xc2], y
; CHECK:       rtl
entry:
  %buf = alloca [4 x i16], align 2
  call void @sink(ptr %buf)
  br label %loop

loop:
  %i = phi i16 [ 0, %entry ], [ %i1, %loop ]
  %a = load i16, ptr %p, align 2
  call void @ext(i16 %a)
  %qb = getelementptr inbounds i16, ptr %q, i32 1
  %b = load i16, ptr %qb, align 2
  %b1 = add i16 %b, %i
  store i16 %b1, ptr %qb, align 2
  %rc = getelementptr inbounds i16, ptr %r, i32 2
  %cc = load i16, ptr %rc, align 2
  %c1 = xor i16 %cc, %b1
  store i16 %c1, ptr %rc, align 2
  %pc = getelementptr inbounds i16, ptr %p, i32 2
  store i16 %c1, ptr %pc, align 2
  %i1 = add i16 %i, 1
  %e = icmp eq i16 %i1, %n
  br i1 %e, label %done, label %loop

done:
  ret void
}
