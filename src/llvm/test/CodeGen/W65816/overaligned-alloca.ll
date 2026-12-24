; Frame lowering never aligns S, so a local that asks for more than the 2
; bytes any type has is given room to spare and its address rounded up.  So is
; one of bytes that asks for 2: that is __builtin_alloca, or a char buffer with
; an int in it.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O0 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

declare void @use(ptr)

; CHECK-LABEL: aligned16:
; CHECK:       and	#0xfff0
; CHECK:       jsl	use
define void @aligned16() {
  %a = alloca [16 x i8], align 16
  call void @use(ptr %a)
  ret void
}

; CHECK-LABEL: aligned2:
; CHECK:       and	#0xfffe
; CHECK:       jsl	use
define void @aligned2() {
  %a = alloca [16 x i8], align 2
  call void @use(ptr %a)
  ret void
}

; CHECK-LABEL: bytes:
; CHECK-NOT:   and
; CHECK:       jsl	use
define void @bytes() {
  %a = alloca [16 x i8], align 1
  call void @use(ptr %a)
  ret void
}

; CHECK-LABEL: words:
; CHECK-NOT:   and
; CHECK:       jsl	use
define void @words() {
  %a = alloca [8 x i16], align 2
  call void @use(ptr %a)
  ret void
}

; CHECK-LABEL: dynamic16:
; CHECK:       and	#0xfff0
; CHECK:       jsl	use
define void @dynamic16(i16 %n) {
  %a = alloca i8, i16 %n, align 16
  call void @use(ptr %a)
  ret void
}

; S goes down to an odd address, so that the block above it is even.
; CHECK-LABEL: dynamic2:
; CHECK:       ora	#0x1
; CHECK-NEXT:  tcs
; CHECK:       jsl	use
define void @dynamic2(i16 %n) {
  %a = alloca i8, i16 %n, align 2
  call void @use(ptr %a)
  ret void
}
