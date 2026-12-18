; RUN: llc -mtriple=w65816 -O0 < %s | FileCheck %s

; A store through a pointer with an offset stages the pointer at $E0..$E2.
; The `sta 0xe2` did not name its use of A, so the -O0 allocator put the
; stored value's reload between the load of the pointer's bank and it, and
; the value became the bank:
;   lda 0x9, s / lda 0x3, s / sta 0xe2 / ldy #0x2 / sta [0xe0], y

define void @st(ptr %p, i32 %v) noinline optnone {
; CHECK-LABEL: st:
; CHECK:       stx 0xd0
; CHECK:       sta [0xe0], y
; CHECK:       sta 0xe2
; CHECK-NEXT:  lda 0x{{[0-9a-f]+}}, s
; CHECK-NEXT:  ldy #0x2
; CHECK-NEXT:  sta [0xe0], y
  %pa = alloca ptr, align 2
  %va = alloca i32, align 2
  store ptr %p, ptr %pa, align 2
  store i32 %v, ptr %va, align 2
  %v2 = load i32, ptr %va, align 2
  %p2 = load ptr, ptr %pa, align 2
  store i32 %v2, ptr %p2, align 2
  ret void
}
