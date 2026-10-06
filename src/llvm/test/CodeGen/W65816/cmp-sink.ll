; Pin: W65816CmpSink moves the compare of a BEQ / BNE / BMI / BPL down past
; the back-edge COPYs that PHI elimination put between them, so the copies
; (LDA / STA after allocation) land above the compare and the flags need no
; PHP / PLP wrap.  `while (p != end) s += *p++;` on 16-bit elements: before
; the pass both latch compares (the low and the high half of the pointer)
; were wrapped.  A BCC / BCS keeps its place: loads leave C alone, and the
; end of a CMP / SBC carry chain is better left next to its first half
; (cmp-prepare.ll's postinc_ult pins that shape).
;
; Since W65816SinkLoopInc the pointer's step lands below the load through
; it, so the pointer is bumped in place and only the sum's back-edge COPY
; is left above each compare.  (The loop is what is pinned: since
; W65816SplitLoopExits the entry block's copy of the zero-trip result may
; land after its compare, a wrap paid once per call.)
;
; RUN: llc -mtriple=w65816 -O2 -print-after=w65816-cmp-sink -o /dev/null < %s 2>&1 | FileCheck %s --check-prefix=MIR
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define i16 @sum16(ptr %p, ptr %end) {
; MIR-LABEL: Machine code for function sum16
; MIR:       [[LO:%[0-9]+]]:acc16 = ADCi16imm [[LO]]:acc16(tied-def 0), 2
; MIR-NEXT:  [[HI:%[0-9]+]]:acc16 = ADCEi16imm [[HI]]:acc16(tied-def 0), 0
; MIR:       ADCfi
; MIR:       COPY
; MIR-NEXT:  CMPfi [[LO]]:acc16
; MIR-NEXT:  BNE
; MIR:       COPY
; MIR-NEXT:  CMPfi [[HI]]:acc16
; MIR-NEXT:  BNE
; CHECK-LABEL: sum16:
; CHECK:       Loop Header
; CHECK-NOT:   php
; CHECK:       rtl
entry:
  %cmp.not3 = icmp eq ptr %p, %end
  br i1 %cmp.not3, label %while.end, label %while.body

while.body:
  %s.05 = phi i16 [ %add, %while.body ], [ 0, %entry ]
  %p.addr.04 = phi ptr [ %incdec.ptr, %while.body ], [ %p, %entry ]
  %incdec.ptr = getelementptr inbounds nuw i8, ptr %p.addr.04, i32 2
  %0 = load i16, ptr %p.addr.04, align 2
  %add = add i16 %0, %s.05
  %cmp.not = icmp eq ptr %incdec.ptr, %end
  br i1 %cmp.not, label %while.end, label %while.body

while.end:
  %s.0.lcssa = phi i16 [ 0, %entry ], [ %add, %while.body ]
  ret i16 %s.0.lcssa
}
