; `g = 0; f(0);` needs its 0 in A after the store.  W65816FarPtrStageReuse
; deletes the second `lda #0`; it left the store marked as A's last use, and
; AsmPrinter then turned `lda #0 ; sta g` into `stz g`: f got whatever A held.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

@g = dso_local global i16 0, align 2
declare dso_local i16 @f(i16 noundef)
declare dso_local void @nothing()

; CHECK-LABEL: argument:
; CHECK: lda #0x0
; CHECK-NEXT: sta g
; CHECK-NEXT: jsl f
define void @argument() {
  store i16 0, ptr @g, align 2
  %r = call i16 @f(i16 noundef 0)
  ret void
}

; Nothing reads A: still stz.
; CHECK-LABEL: noArgument:
; CHECK: stz g
; CHECK-NEXT: jsl nothing
define void @noArgument() {
  store i16 0, ptr @g, align 2
  call void @nothing()
  ret void
}
