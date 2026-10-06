; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
;
; W65816StackRelToImg must not promote the caller's stack arguments to DP
; words.  It keys slots by "logical" offsets that count the PHAs of a
; small-frame prologue, so there the arguments start at logical offset 4,
; not at FrameSize + 4 as with a TCS prologue.  Measuring from the body SP
; in both cases let this function (libc's ungetc: a 4-byte PHA frame, the
; FILE pointer read four times) move its pointer argument to $D0/$D2 as a
; far-pointer home that nothing ever stored, then write through it.
;
; The pointer must be read from its stack slots (0x8,s / 0xa,s here) every
; time, and no DP word may stand in for it.

target triple = "w65816"

define i16 @ungetcLike(i16 %c, ptr %stream) {
; CHECK-LABEL: ungetcLike:
; CHECK:       pha
; CHECK-NEXT:  pha
; CHECK-NOT:   tcs
; CHECK:       lda 0x8, s
; CHECK-NEXT:  ora 0xa, s
; CHECK:       lda 0x8, s
; CHECK-NEXT:  sta 0xe0
; CHECK-NEXT:  lda 0xa, s
; CHECK-NEXT:  sta 0xe2
; CHECK:       lda [0xe0], y
; CHECK-NOT:   [0xd{{[0-9a-f]}}], y
; CHECK:       rtl
entry:
  %tobool = icmp eq ptr %stream, null
  %cmp = icmp slt i16 %c, 0
  %or.cond = or i1 %cmp, %tobool
  br i1 %or.cond, label %return, label %if.end

if.end:
  %unget = getelementptr inbounds nuw i8, ptr %stream, i32 22
  %0 = load i16, ptr %unget, align 2
  %cmp1 = icmp sgt i16 %0, -1
  br i1 %cmp1, label %return, label %if.end3

if.end3:
  %and = and i16 %c, 255
  store i16 %and, ptr %unget, align 2
  %eof = getelementptr inbounds nuw i8, ptr %stream, i32 2
  store i8 0, ptr %eof, align 2
  br label %return

return:
  %retval.0 = phi i16 [ %and, %if.end3 ], [ -1, %entry ], [ -1, %if.end ]
  ret i16 %retval.0
}
