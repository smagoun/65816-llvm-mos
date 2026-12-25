; Pin: a loop that walks far pointers to an end mark leaves them where they are
; and steps Y, their common offset; the bank steps when Y comes round to 0
; (W65816FarPtrStageReuse::indexWalk).  A counter for the length, which LSR
; adds, goes: it is the pointer less its start (W65816UnLSR::dropCounters).
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_INDEX_WALKS=1 W65816_DISABLE_DROP_COUNTERS=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=OFF

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

; CHECK-LABEL: length:
; CHECK:       ldy #0x0
; CHECK:       Loop Header
; CHECK-NEXT:  lda [0x[[P:d[0-9a-f]]]], y
; CHECK-NEXT:  iny
; CHECK-NEXT:  bne .L[[S:tmp[0-9]+]]
; CHECK-NEXT:  inc 0xd
; CHECK-NEXT:  .L[[S]]:
; CHECK-NEXT:  and #0xff
; CHECK-NEXT:  bne
; CHECK:       tya
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc 0x[[P]]
; CHECK:       rtl
; OFF-LABEL:   length:
; OFF-NOT:     iny
; OFF:         rtl
define i16 @length(ptr %s) {
entry:
  br label %loop
loop:
  %p = phi ptr [ %s, %entry ], [ %n, %loop ]
  %c = load i8, ptr %p, align 1
  %z = icmp eq i8 %c, 0
  %n = getelementptr inbounds i8, ptr %p, i32 1
  br i1 %z, label %done, label %loop
done:
  %a = ptrtoint ptr %p to i32
  %b = ptrtoint ptr %s to i32
  %d = sub i32 %a, %b
  %t = trunc i32 %d to i16
  ret i16 %t
}

; Two pointers, one Y; the first bank's step hides the flags from the second.
; CHECK-LABEL: copy:
; CHECK:       Loop Header
; CHECK-NEXT:  lda [0xd{{.}}], y
; CHECK-NEXT:  sep #0x20
; CHECK-NEXT:  sta [0xd{{.}}], y
; CHECK-NEXT:  rep #0x20
; CHECK-NEXT:  iny
; CHECK-NEXT:  bne
; CHECK-NEXT:  inc 0xd
; CHECK:       cpy #0x0
; CHECK-NEXT:  bne
; CHECK-NEXT:  inc 0xd
; CHECK:       and #0xff
; CHECK-NEXT:  bne
define void @copy(ptr %d, ptr %s) {
entry:
  br label %loop
loop:
  %p = phi ptr [ %s, %entry ], [ %pn, %loop ]
  %q = phi ptr [ %d, %entry ], [ %qn, %loop ]
  %c = load i8, ptr %p, align 1
  store i8 %c, ptr %q, align 1
  %pn = getelementptr inbounds i8, ptr %p, i32 1
  %qn = getelementptr inbounds i8, ptr %q, i32 1
  %z = icmp eq i8 %c, 0
  br i1 %z, label %done, label %loop
done:
  ret void
}

; Words: Y goes by 2 and still meets 0.
; CHECK-LABEL: words:
; CHECK:       Loop Header
; CHECK:       lda [0xd{{.}}], y
; CHECK:       iny
; CHECK-NEXT:  iny
; CHECK-NEXT:  bne
define i16 @words(ptr %s) {
entry:
  br label %loop
loop:
  %p = phi ptr [ %s, %entry ], [ %n, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %sn, %loop ]
  %c = load i16, ptr %p, align 1
  %sn = xor i16 %sum, %c
  %z = icmp eq i16 %c, 0
  %n = getelementptr inbounds i8, ptr %p, i32 2
  br i1 %z, label %done, label %loop
done:
  ret i16 %sn
}
