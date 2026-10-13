; Pin: branch lengths are the assembler's.  Every branch leaves the code
; generator short; W65816AsmBackend relaxes one only when its final
; displacement does not fit 8 bits -- BRA to BRL, a conditional Bxx to its
; inversion over a BRL (`inv +3 ; brl`).  The branches resolve in the
; assembler (PC-relative fixups): no relocation for link816.
;
; near: 120 bytes to skip.  The old pre-emit expansion lengthened any
;   conditional it estimated past 90 bytes, before the passes that still
;   move code had run.
; far: 130 bytes: the long form.  (The old estimate counted inline asm as
;   0 bytes and left a short branch that link816 rejected.)
; late: a BRA past the function's first 128 bytes, 3 bytes from its
;   target.  The assembler used to relax a BRA by its target's offset in
;   the section instead of the displacement, so it became a BRL.
;
; RUN: llc -mtriple=w65816 -O2 -filetype=obj -o - %s | llvm-objdump --triple=w65816 -dr - | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

declare void @ext(i16)

; CHECK-LABEL: <near>:
; CHECK:       f0 78 beq 120
; CHECK-NOT:   Unknown
; CHECK:       rtl
define void @near(i16 %x) {
entry:
  %c = icmp eq i16 %x, 0
  br i1 %c, label %skip, label %body
body:
  call void asm sideeffect ".fill 120, 1, 0xea", ""()
  br label %skip
skip:
  ret void
}

; CHECK-LABEL: <far>:
; CHECK:       d0 03 bne 3
; CHECK-NEXT:  82 82 00 brl 130
; CHECK-NOT:   Unknown
; CHECK:       rtl
define void @far(i16 %x) {
entry:
  %c = icmp eq i16 %x, 0
  br i1 %c, label %skip, label %body
body:
  call void asm sideeffect ".fill 130, 1, 0xea", ""()
  br label %skip
skip:
  ret void
}

; CHECK-LABEL: <late>:
; CHECK:       f0 05 beq 5
; CHECK:       80 03 bra 3
; CHECK:       jsl
define void @late(i16 %x) {
entry:
  call void asm sideeffect ".fill 200, 1, 0xea", ""()
  %c = icmp eq i16 %x, 0
  br i1 %c, label %then, label %else
then:
  call void @ext(i16 1)
  br label %join
else:
  call void @ext(i16 2)
  br label %join
join:
  call void @ext(i16 3)
  ret void
}
