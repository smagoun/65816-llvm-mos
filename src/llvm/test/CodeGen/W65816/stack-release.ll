; Pin: stack releases (a call's argument cleanup, the epilogue's frame
; release) and the prologue's frame allocation take the cheapest form for
; what must survive them, by W65816Helpers::cycleByteCost (a cycle is worth
; two bytes): N/2 PLY (5 cycles each), TSC/CLC/ADC/TCS (9) when A is free,
; that inside TAY/TYA (13) when A holds a value.  The old fixed thresholds
; pulled up to seven PLYs after a call (35 cycles) and kept A through
; TAY/TYA in every epilogue, void ones included.
;
; W65816ReturnPopMerge folds the releases on a path into a return into one:
; `tailish` pays 9 cycles where it paid 18 (and, before the cost model, 15
; plus 15 in PLYs).
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_RETURN_POP_MERGE=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=NOMERGE

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

declare void @take3(i16, i16, i16, i16)
declare i16 @get3(i16, i16, i16, i16)
declare i16 @get4(i16, i16, i16, i16, i16)
declare void @use(ptr)
@sink = global i16 0

; A void call: A is dead after it, so three words go in one TSC/CLC/ADC/TCS.
; CHECK-LABEL: voidCall:
; CHECK:       jsl take3
; CHECK-NEXT:  tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0x6
; CHECK-NEXT:  tcs
; CHECK-NEXT:  lda #0x1
define void @voidCall(i16 %a, i16 %b) {
entry:
  call void @take3(i16 %a, i16 %b, i16 %a, i16 %b)
  store volatile i16 1, ptr @sink
  ret void
}

; The call's value is used: three words are three PLYs (15 cycles, 3 bytes
; against 13 and 8) ...
; CHECK-LABEL: valCall3:
; CHECK:       jsl get3
; CHECK-NEXT:  ply
; CHECK-NEXT:  ply
; CHECK-NEXT:  ply
; CHECK-NEXT:  sta sink
define i16 @valCall3(i16 %a, i16 %b) {
entry:
  %r = call i16 @get3(i16 %a, i16 %b, i16 %a, i16 %b)
  store volatile i16 %r, ptr @sink
  ret i16 %r
}

; ... four go through TAY ... TYA.
; CHECK-LABEL: valCall4:
; CHECK:       jsl get4
; CHECK-NEXT:  tay
; CHECK-NEXT:  tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0x8
; CHECK-NEXT:  tcs
; CHECK-NEXT:  tya
define i16 @valCall4(i16 %a, i16 %b) {
entry:
  %r = call i16 @get4(i16 %a, i16 %b, i16 %a, i16 %b, i16 %a)
  store volatile i16 %r, ptr @sink
  ret i16 %r
}

; A void function's epilogue keeps nothing in A; its argument does come in
; in A, so the prologue keeps it.
; CHECK-LABEL: voidFrame:
; CHECK:       tay
; CHECK-NEXT:  tsc
; CHECK-NEXT:  sec
; CHECK-NEXT:  sbc #0xa
; CHECK-NEXT:  tcs
; CHECK-NEXT:  tya
; CHECK:       sta sink
; CHECK-NEXT:  tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0xa
; CHECK-NEXT:  tcs
; CHECK-NEXT:  rtl
define void @voidFrame(i16 %a) {
entry:
  %buf = alloca [8 x i8], align 1
  call void @use(ptr %buf)
  store volatile i16 %a, ptr @sink
  ret void
}

; Call, then return: one release for the arguments and the frame.
; CHECK-LABEL: tailish:
; CHECK:       jsl take3
; CHECK-NEXT:  tsc
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0x12
; CHECK-NEXT:  tcs
; CHECK-NEXT:  rtl
; NOMERGE-LABEL: tailish:
; NOMERGE:       jsl take3
; NOMERGE-NEXT:  tsc
; NOMERGE-NEXT:  clc
; NOMERGE-NEXT:  adc #0x6
; NOMERGE-NEXT:  tcs
; NOMERGE-NEXT:  tsc
; NOMERGE-NEXT:  clc
; NOMERGE-NEXT:  adc #0xc
; NOMERGE-NEXT:  tcs
; NOMERGE-NEXT:  rtl
define void @tailish(i16 %a) {
entry:
  %buf = alloca [6 x i8], align 1
  store volatile i16 %a, ptr %buf
  call void @take3(i16 %a, i16 %a, i16 %a, i16 %a)
  ret void
}

; No argument in A: no TAY / TYA in the prologue either.
; CHECK-LABEL: noArgFrame:
; CHECK:       rep #0x30
; CHECK-NEXT:  tsc
; CHECK-NEXT:  sec
; CHECK-NEXT:  sbc #0x8
; CHECK-NEXT:  tcs
define void @noArgFrame() {
entry:
  %buf = alloca [8 x i8], align 1
  call void @use(ptr %buf)
  ret void
}
