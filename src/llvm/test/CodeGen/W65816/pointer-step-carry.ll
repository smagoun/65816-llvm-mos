; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
;
; A far pointer that steps by a constant: the bank word changes only when the
; low word carries (step up) or borrows (step down), so it is an INC / DEC
; behind a branch, not a second 16-bit addition (W65816I32IncFold, late run).

target triple = "w65816"

; CHECK-LABEL: up:
; CHECK:      adc #0x6
; CHECK-NEXT: sta [[P:0x[0-9a-f]+]]
; CHECK-NEXT: bcc [[L:.Ltmp[0-9]+]]
; CHECK-NEXT: inc 0x
; CHECK-NEXT: [[L]]:
; CHECK-NOT:  adc #0x0
; CHECK:      rtl
define i16 @up(ptr %p, i16 %k) {
entry:
  br label %loop
loop:
  %q = phi ptr [ %p, %entry ], [ %n, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s1, %loop ]
  %v = load volatile i16, ptr %q
  %s1 = add i16 %s, %v
  %n = getelementptr i8, ptr %q, i32 6
  %c = icmp ne i16 %v, %k
  br i1 %c, label %loop, label %done
done:
  ret i16 %s1
}

; CHECK-LABEL: down:
; CHECK:      adc #0xfffe
; CHECK-NEXT: sta [[P:0x[0-9a-f]+]]
; CHECK-NEXT: bcs [[L:.Ltmp[0-9]+]]
; CHECK-NEXT: dec 0x
; CHECK-NEXT: [[L]]:
; CHECK-NOT:  adc #0xffff
; CHECK:      rtl
define i16 @down(ptr %p, i16 %k) {
entry:
  br label %loop
loop:
  %q = phi ptr [ %p, %entry ], [ %n, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s1, %loop ]
  %v = load volatile i16, ptr %q
  %s1 = add i16 %s, %v
  %n = getelementptr i8, ptr %q, i32 -2
  %c = icmp ne i16 %v, %k
  br i1 %c, label %loop, label %done
done:
  ret i16 %s1
}
