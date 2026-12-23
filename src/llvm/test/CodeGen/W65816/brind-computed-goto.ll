; Pin: ISD::BRIND (computed-goto / IR `indirectbr`) lowers via the
; __indirTarget DP $00B8 slot.  Without LowerBRIND, llc aborts with
; "Cannot select: brind ... t<N>: i32 = REG_SEQUENCE ..." because the
; default legalizer has no pattern for `brind` of an i32 (Wide32)
; pointer under p:32:16.
;
; LowerBRIND extracts sub_lo of the i32 target and stores it, less 1, to
; direct page $B8 (the shared __indirTarget slot — see libgcc.s); the
; BRINDpseudo expands to `pei ($B8) ; rts`, and RTS adds the 1.  It used to
; be `jmp ($00B8)`, whose vector is always at $00:00B8: with D != 0, as the
; GS/OS Loader and GNO have it, the store went elsewhere.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

; Minimal computed-goto repro: `goto *labels[sel]` over 3 block
; addresses.  Prior to LowerBRIND this crashed during isel.
define i16 @test_cgoto(i16 %sel) {
; CHECK-LABEL: test_cgoto:
; CHECK:       dec	a
; CHECK-NEXT:  sta	0xb8
; CHECK-NEXT:  pei	0xb8
; CHECK-NEXT:  rts
entry:
  %cmp = icmp ult i16 %sel, 3
  br i1 %cmp, label %dispatch, label %fail

dispatch:
  %idx = zext i16 %sel to i32
  %addr = getelementptr inbounds [3 x ptr], ptr @labels, i32 0, i32 %idx
  %tgt = load ptr, ptr %addr
  indirectbr ptr %tgt, [label %L0, label %L1, label %L2]

L0:
  ret i16 10
L1:
  ret i16 20
L2:
  ret i16 30
fail:
  ret i16 0
}

@labels = internal constant [3 x ptr] [
  ptr blockaddress(@test_cgoto, %L0),
  ptr blockaddress(@test_cgoto, %L1),
  ptr blockaddress(@test_cgoto, %L2)
]
