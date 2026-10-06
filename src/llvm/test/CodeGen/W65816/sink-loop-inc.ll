; Pin: W65816SinkLoopInc moves a loop-carried step below the last use of
; the value it steps, so the old and new values do not overlap and the
; coalescer gives them one home: no back-edge copy, and a far pointer's
; `p++` becomes the in-place `inc dp ; bne ; inc dp+2`.
;
; sumPtr (`while (p != end) s += *p++;`): the scheduler put the pointer's
; ADC / ADCE pair above the load through the old pointer.  The pair must
; land after the load ([$E0],Y with $E0 / $E2 staged from the old value),
; and the loop then bumps the pointer's DP home in place.  It used to step
; into a second pair of words and copy them back every trip (+8
; instructions a trip; MAME: 169079 -> 115088 cycles for 2047 bytes).
;
; counterArg: an i16 `i++` whose old value is still passed after it.  The
; INA lands after the old value's last use (the PUSH16 of the argument)
; and the counter's home is incremented in place.
;
; splitLatch: the back edge leaves from a second test block the step's
; block runs straight into (`while (*++p && state != 1)`, CoreMark's
; core_state_transition).  The step was skipped because the PHI took it
; from that block; the pointer was then stepped into a second pair of
; words and copied back every trip.
;
; RUN: llc -mtriple=w65816 -O2 -stop-after=w65816-sink-loop-inc < %s | FileCheck %s --check-prefix=MIR
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target triple = "w65816"

@gOut16 = global i16 0

define i16 @sumPtr(ptr %p, ptr %end) {
; MIR-LABEL: name: sumPtr
; MIR:       bb.2.while.body:
; MIR:       PHI
; MIR-NEXT:  [[LO:%[0-9]+]]:acc16 = PHI
; MIR-NEXT:  [[HI:%[0-9]+]]:acc16 = PHI
; MIR:       LDA_DPIndLongY 224
; MIR:       ADCi16imm [[LO]], 1
; MIR-NEXT:  ADCEi16imm [[HI]], 0
; CHECK-LABEL: sumPtr:
; CHECK:       [[LOOP:.LBB0_[0-9]+]]: ; %while.body{{$}}
; CHECK-NEXT:  ; =>This Inner Loop Header
; CHECK-NEXT:  lda [0x[[PLO:d[0-9a-f]]]], y
; CHECK:       inc 0x[[PLO]]
; CHECK-NEXT:  bne
; CHECK-NEXT:  inc 0x{{d[0-9a-f]}}
; CHECK-NOT:   sta 0x[[PLO]]
; CHECK:       bne [[LOOP]]
entry:
  %cmp.not4 = icmp eq ptr %p, %end
  br i1 %cmp.not4, label %while.end, label %while.body

while.body:
  %s.06 = phi i16 [ %add, %while.body ], [ 0, %entry ]
  %p.addr.05 = phi ptr [ %incdec.ptr, %while.body ], [ %p, %entry ]
  %incdec.ptr = getelementptr inbounds nuw i8, ptr %p.addr.05, i32 1
  %0 = load i8, ptr %p.addr.05, align 1
  %conv = zext i8 %0 to i16
  %add = add i16 %s.06, %conv
  %cmp.not = icmp eq ptr %incdec.ptr, %end
  br i1 %cmp.not, label %while.end, label %while.body

while.end:
  %s.0.lcssa = phi i16 [ 0, %entry ], [ %add, %while.body ]
  store volatile i16 %s.0.lcssa, ptr @gOut16, align 2
  ret i16 %s.0.lcssa
}

define i16 @counterArg(i16 %n) {
; MIR-LABEL: name: counterArg
; MIR:       [[I:%[0-9]+]]:acc16 = PHI
; MIR:       $a = COPY [[I]]
; MIR-NEXT:  PUSH16
; MIR-NEXT:  {{%[0-9]+}}:acc16 = INA_PSEUDO [[I]]
; CHECK-LABEL: counterArg:
; CHECK:       lda 0x[[C:d[0-9a-f]]]
; CHECK-NEXT:  pha
; CHECK-NEXT:  inc a
; CHECK-NEXT:  sta 0x[[C]]
; CHECK-NEXT:  jsl __mulhi3
entry:
  br label %loop

loop:
  %i = phi i16 [ 0, %entry ], [ %i.next, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s.next, %loop ]
  %i.next = add i16 %i, 1
  %t = mul i16 %i.next, %i
  %s.next = add i16 %s, %t
  %c = icmp ult i16 %i.next, %n
  br i1 %c, label %loop, label %done

done:
  ret i16 %s.next
}

define i16 @splitLatch(ptr %s, i16 %st0) {
; CHECK-LABEL: splitLatch:
; CHECK:       Loop Header
; CHECK:       lda [0x[[P:d[0-9a-f]]]], y
; CHECK-NEXT:  tax
; CHECK-NEXT:  inc 0x[[P]]
; CHECK-NOT:   sta 0x[[P]]
; CHECK:       rtl
entry:
  %c0 = load i8, ptr %s, align 1
  %z0 = icmp eq i8 %c0, 0
  br i1 %z0, label %exit, label %body

body:
  %p = phi ptr [ %s, %entry ], [ %pn, %latch2 ]
  %st = phi i16 [ %st0, %entry ], [ %stn, %latch2 ]
  %stn = xor i16 %st, 3
  %pn = getelementptr inbounds i8, ptr %p, i32 1
  %c = load i8, ptr %pn, align 1
  %nz = icmp ne i8 %c, 0
  br i1 %nz, label %latch2, label %exit

latch2:
  %go = icmp ne i16 %stn, 1
  br i1 %go, label %body, label %exit

exit:
  %r = phi i16 [ %st0, %entry ], [ %stn, %body ], [ %stn, %latch2 ]
  ret i16 %r
}
