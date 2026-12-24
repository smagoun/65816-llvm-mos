; An "m" operand: its address is in a pair of direct-page words, and it prints
; as [dp], which reaches any bank.  Selecting one used to stop the compiler.
;
; RUN: llc -mtriple=w65816 -O0 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"
@g = global i16 0

; CHECK-LABEL: load:
; CHECK:       ;APP
; CHECK-NEXT:  lda [0x{{[cd][0-9a-f]}}]
define i16 @load(ptr %p) {
  %r = call i16 asm sideeffect "lda $1", "={a},*m"(ptr elementtype(i16) %p)
  ret i16 %r
}

; Each operand has an address of its own; an index can follow it.
; CHECK-LABEL: two:
; CHECK:       ;APP
; CHECK-NEXT:  lda [[P:\[0x[cd][0-9a-f]\]]]
; CHECK-NOT:   sta [[P]]
; CHECK:       sta [0x{{[cd][0-9a-f]}}], y
define void @two(ptr %p, ptr %q) {
  call void asm sideeffect "lda $1\0Asta $0,y", "=*m,*m,~{a}"(ptr elementtype(i16) %q, ptr elementtype(i16) %p)
  ret void
}

; A global and a local, with a value in A.
; CHECK-LABEL: places:
; CHECK:       ;APP
; CHECK-NEXT:  sta [0x{{[cd][0-9a-f]}}]
; CHECK-NEXT:  sta [0x{{[cd][0-9a-f]}}]
define i16 @places(i16 %v) {
  %l = alloca i16
  call void asm sideeffect "sta $0\0Asta $1", "=*m,=*m,{a}"(ptr elementtype(i16) @g, ptr elementtype(i16) %l, i16 %v)
  %r = load i16, ptr %l
  ret i16 %r
}
