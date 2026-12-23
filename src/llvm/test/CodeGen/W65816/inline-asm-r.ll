; An "r" operand is in the direct page, each one in its own place, and prints
; as its address.  They were all put in A, so that `"r"(x), "r"(y)` gave the
; asm one value twice, and %0 was an error.  A 32-bit one is a pair of words
; that prints as the address of the low one, so a pointer can be used as is.
;
; RUN: llc -mtriple=w65816 -O0 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

; CHECK-LABEL: add:
; CHECK:       ;APP
; CHECK:       lda [[X:0x[cd][0-9a-f]]]
; CHECK-NOT:   adc [[X]]
; CHECK:       adc 0x{{[cd][0-9a-f]}}
; CHECK-NEXT:  sta 0x{{[cd][0-9a-f]}}
define i16 @add(i16 %x, i16 %y) {
  %r = call i16 asm sideeffect "clc\0Alda $1\0Aadc $2\0Asta $0", "=r,r,r,~{a}"(i16 %x, i16 %y)
  ret i16 %r
}

; CHECK-LABEL: deref:
; CHECK:       lda [0x{{[cd][0-9a-f]}}]
define i16 @deref(ptr %p) {
  %r = call i16 asm sideeffect "lda [$1]", "={a},r"(ptr %p)
  ret i16 %r
}

; The way into the direct page is through A, so A is still loaded last.
; CHECK-LABEL: both:
; CHECK:       sta 0x{{[cd][0-9a-f]}}
; CHECK:       {{lda|txa|tya|pla}}
; CHECK-NEXT:  ;APP
define i16 @both(i16 %x, i16 %y) {
  %r = call i16 asm sideeffect "clc\0Aadc $2", "={a},{a},r"(i16 %x, i16 %y)
  ret i16 %r
}
