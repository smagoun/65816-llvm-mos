; RUN: llc -mtriple=w65816 -filetype=obj < %s | llvm-objdump --triple=w65816 -d - | FileCheck %s

; A global whose section name contains ".far" is not in the DBR bank: every
; access is long or long,x, and the bank half of its address is a linked
; immediate, not the program bank at $BE.

@w = global i16 0, section ".bss.far.w"
@tab = global [100 x i16] zeroinitializer, section ".bss.far.tab"
@near = global i16 0

; CHECK-LABEL: <load>:
; CHECK: af 00 00 00
define i16 @load() {
  %v = load i16, ptr @w
  ret i16 %v
}

; There is no inc long.
; CHECK-LABEL: <inc>:
; CHECK-NOT: ee 00 00
; CHECK: 8f 00 00 00
define void @inc() {
  %v = load i16, ptr @w
  %n = add i16 %v, 1
  store i16 %n, ptr @w
  ret void
}

; Nor stz long; the near store may use the same zero.
; CHECK-LABEL: <zero>:
; CHECK-NOT: 9c 00 00
; CHECK: 8f 00 00 00
define void @zero() {
  store i16 0, ptr @w
  ret void
}

; CHECK-LABEL: <index>:
; CHECK: bf 00 00 00
define i16 @index(i32 %i) {
  %j = and i32 %i, 63
  %p = getelementptr [100 x i16], ptr @tab, i32 0, i32 %j
  %v = load i16, ptr %p
  ret i16 %v
}

; An index that may be negative: X is the whole address within the bank, and
; the operand only names the bank.
; CHECK-LABEL: <signedindex>:
; CHECK: 69 00 00
; CHECK-NEXT: aa
; CHECK-NEXT: bf 00 00 00
define i16 @signedindex(i16 %i) {
  %s = sext i16 %i to i32
  %p = getelementptr i16, ptr @tab, i32 %s
  %v = load i16, ptr %p
  ret i16 %v
}

; CHECK-LABEL: <address>:
; CHECK-NOT: a5 be
; CHECK: rtl
define ptr @address() {
  ret ptr @tab
}

; CHECK-LABEL: <nearaddress>:
; CHECK: a5 be
define ptr @nearaddress() {
  ret ptr @near
}
