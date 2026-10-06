; Pin: an access to a global array at a variable index is `lda G+K,x` /
; `sta G+K,x` (DBR-relative absolute indexed, the bank every global lives
; in), not a far pointer `#G` + `lda $BE` staged into $E0/$E2 for
; `lda [$E0],y`.  The access is based on G, so a valid program keeps
; the offset inside G (at most 64K): X is that offset's low word.  A
; constant K stays in the operand only when the index is known not
; negative; otherwise it is added into X.  A global of unknown size
; keeps the far pointer.  Space Taxi's per-cell table lookups
; (kCellRow[cell >> 3], gRender.dirtyColMin[row]) were the motivating
; case.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

%struct.R = type { [25 x i8], [25 x i8], [10 x i16] }

@tab = dso_local global [256 x i16] zeroinitializer, align 2
@bytes = dso_local global [125 x i8] zeroinitializer, align 1
@longs = dso_local global [16 x i32] zeroinitializer, align 2
@rec = dso_local global %struct.R zeroinitializer, align 2
@vbytes = dso_local global [8 x i8] zeroinitializer, align 1
@unsized = external global [0 x i8], align 1

; u16 element, u16 index: X = i << 1.
define i16 @wordIndex(i16 zeroext %i) {
; CHECK-LABEL: wordIndex:
; CHECK:       asl a
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda tab, x
; CHECK-NOT:   0xbe
; CHECK:       rtl
  %idx = zext i16 %i to i32
  %p = getelementptr inbounds [256 x i16], ptr @tab, i32 0, i32 %idx
  %v = load i16, ptr %p, align 2
  ret i16 %v
}

; A byte reads the word and masks.  The index is a right shift of a
; zero-extended value: computed in 16 bits.
define i16 @byteShiftIndex(i16 zeroext %cell) {
; CHECK-LABEL: byteShiftIndex:
; CHECK:       lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  lsr a
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda bytes, x
; CHECK-NEXT:  and #0xff
; CHECK-NOT:   0xbe
; CHECK:       rtl
  %c = zext i16 %cell to i32
  %s = lshr i32 %c, 3
  %p = getelementptr inbounds i8, ptr @bytes, i32 %s
  %v = load i8, ptr %p, align 1
  %r = zext i8 %v to i16
  ret i16 %r
}

; A field offset with a known non-negative index stays in the operand.
define void @fieldByteStore(i8 zeroext %r, i8 %v) {
; CHECK-LABEL: fieldByteStore:
; CHECK:       tax
; CHECK:       sep #0x20
; CHECK-NEXT:  sta rec+25, x
; CHECK-NEXT:  rep #0x20
; CHECK-NOT:   0xbe
; CHECK:       rtl
  %i = zext i8 %r to i32
  %f = getelementptr inbounds i8, ptr @rec, i32 25
  %p = getelementptr inbounds i8, ptr %f, i32 %i
  store i8 %v, ptr %p, align 1
  ret void
}

; A signed index may be negative: the field offset moves into X.
define i16 @fieldSignedIndex(i16 %i) {
; CHECK-LABEL: fieldSignedIndex:
; CHECK:       asl a
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #0x32
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda rec, x
; CHECK:       rtl
  %s = sext i16 %i to i32
  %p = getelementptr inbounds %struct.R, ptr @rec, i32 0, i32 2, i32 %s
  %v = load i16, ptr %p, align 2
  ret i16 %v
}

; An i32 element: both halves off the same X.
define i32 @longIndex(i16 zeroext %i) {
; CHECK-LABEL: longIndex:
; CHECK:       asl a
; CHECK-NEXT:  asl a
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda longs, x
; CHECK:       lda longs+2, x
; CHECK-NOT:   0xbe
; CHECK:       rtl
  %idx = zext i16 %i to i32
  %p = getelementptr inbounds [16 x i32], ptr @longs, i32 0, i32 %idx
  %v = load i32, ptr %p, align 2
  ret i32 %v
}

; A volatile byte keeps its 8-bit access.
define i8 @volatileByte(i8 zeroext %i) {
; CHECK-LABEL: volatileByte:
; CHECK:       tax
; CHECK-NEXT:  sep #0x20
; CHECK-NEXT:  lda vbytes, x
; CHECK-NEXT:  rep #0x20
; CHECK:       rtl
  %idx = zext i8 %i to i32
  %p = getelementptr inbounds [8 x i8], ptr @vbytes, i32 0, i32 %idx
  %v = load volatile i8, ptr %p, align 1
  ret i8 %v
}

; No size, no bound: the far pointer stays.
define i8 @unsizedByte(i16 zeroext %i) {
; CHECK-LABEL: unsizedByte:
; CHECK:       lda 0xbe
; CHECK:       lda [0xe0], y
; CHECK:       rtl
  %idx = zext i16 %i to i32
  %p = getelementptr inbounds i8, ptr @unsized, i32 %idx
  %v = load i8, ptr %p, align 1
  ret i8 %v
}
