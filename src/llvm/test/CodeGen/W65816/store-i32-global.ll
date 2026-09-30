; Pin: an i32 store to a global is two abs-16 stores (`sta g`, `sta g+2`),
; as an i32 load from one is two abs-16 loads.  It went through the
; far-pointer ST_PTR path instead: `#g` and the program bank from $BE
; staged into $E0 / $E2 before each half, about 12x the cycles.  A field
; or element (`add global, K`) folds the same way, loads included (the
; high half of an i32 load used to take the far path when the combiner
; had not yet folded its +2 into the global).
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

@gCount = global i32 0
@gPair = global [2 x i32] zeroinitializer

define void @setCount(i32 %v) {
; CHECK-LABEL: setCount:
; CHECK-NOT:   0xe0
; CHECK:       sta gCount
; CHECK-NEXT:  lda 0xd0
; CHECK-NEXT:  sta gCount+2
; CHECK-NEXT:  rtl
  store i32 %v, ptr @gCount
  ret void
}

define void @setSecond(i32 %v) {
; CHECK-LABEL: setSecond:
; CHECK-NOT:   0xe0
; CHECK:       sta gPair+4
; CHECK-NEXT:  lda 0xd0
; CHECK-NEXT:  sta gPair+6
; CHECK-NEXT:  rtl
  %p = getelementptr inbounds [2 x i32], ptr @gPair, i32 0, i32 1
  store i32 %v, ptr %p
  ret void
}

define void @bump() {
; CHECK-LABEL: bump:
; CHECK-NOT:   0xe0
; CHECK:       lda gCount+2
; CHECK:       lda gCount
; CHECK:       sta gCount
; CHECK:       sta gCount+2
; CHECK:       rtl
  %v = load i32, ptr @gCount
  %w = add i32 %v, 1
  store i32 %w, ptr @gCount
  ret void
}
