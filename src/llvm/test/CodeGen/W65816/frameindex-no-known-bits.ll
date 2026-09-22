; Pin: a frame index has no known-zero low bits (W65816TargetLowering::
; computeKnownBitsForFrameIndex). The 65816 stack pointer carries no
; alignment (JSL pushes 3 bytes, PHP 1), so the default known bits from the
; object's alignment let DAGCombine fold `slot + 1` into `slot | 1`: a
; volatile union's second byte was read from the FIRST byte whenever the
; frame base was odd. JoeyLib's Space Taxi lost its collision masks that
; way (2026-09-21).
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; CHECK-LABEL: byte1:
; CHECK-NOT: ora #0x1
; CHECK: rtl
define i8 @byte1(i32 %v) {
entry:
  %u = alloca i32, align 2
  store volatile i32 %v, ptr %u, align 2
  %p1 = getelementptr inbounds i8, ptr %u, i16 1
  %b = load volatile i8, ptr %p1, align 1
  ret i8 %b
}
