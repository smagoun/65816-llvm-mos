; Pin: the bank half of `&sym` for an external-weak symbol is the program
; bank when the symbol is linked and 0 when it is not, decided at run time
; from the low half the linker resolved (0 for an undefined weak):
;
;   lda #weakFn ; beq L ; lda $BE ; L:
;
; It used to be a literal 0, which made an undefined weak a null pointer
; but sent every call through a stored pointer to a DEFINED weak function
; to bank 0: the runtime's `&gsosFlush` hook crashed under GS/OS, where the
; program does not run in bank 0.  Other symbols -- a weak definition, a
; strong declaration, a local function -- read the program bank from $BE.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target triple = "w65816"

@gWeak = global ptr null
@gWeakDef = global ptr null
@gStrong = global ptr null
@gStatic = global ptr null

declare extern_weak void @weakFn()
declare void @strongFn()

define weak void @weakDef() {
  ret void
}

define internal void @staticFn() {
  ret void
}

define void @take() {
; CHECK-LABEL: take:
; CHECK:       lda #weakFn
; CHECK-NEXT:  sta gWeak{{$}}
; CHECK:       lda #weakFn
; CHECK-NEXT:  beq [[NULL:.Ltmp[0-9]+]]
; CHECK-NEXT:  lda 0xbe
; CHECK-NEXT:  [[NULL]]:
; CHECK-NEXT:  sta gWeak+2
; CHECK:       rtl
  store ptr @weakFn, ptr @gWeak
  store ptr @weakDef, ptr @gWeakDef
  store ptr @strongFn, ptr @gStrong
  store ptr @staticFn, ptr @gStatic
  ret void
}

; Each of the other three gets its bank from $BE alone.
define void @takeOthers() {
; CHECK-LABEL: takeOthers:
; CHECK-NOT:   beq
; CHECK-NOT:   lda #0x0
; CHECK-DAG:   sta gWeakDef+2
; CHECK-DAG:   sta gStrong+2
; CHECK-DAG:   sta gStatic+2
; CHECK-NOT:   beq
; CHECK-NOT:   lda #0x0
; CHECK:       rtl
  store ptr @weakDef, ptr @gWeakDef
  store ptr @strongFn, ptr @gStrong
  store ptr @staticFn, ptr @gStatic
  ret void
}
