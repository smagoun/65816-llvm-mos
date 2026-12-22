; Pin: an access to a global array at a variable index is `lda G+K,x` /
; `sta G+K,x` (DBR-relative absolute indexed, the bank every global lives
; in), not a far pointer `#G` + `lda $BE` staged into $E0/$E2 for
; `lda [$E0],y`.  That needs an index known not to be negative: the CPU
; adds X unsigned, so -1 would reach the next bank.  Any other index gets
; `adc #G+K` and `lda |0,x`: X is the address in G's bank, right for
; either sign.  A global of unknown size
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

; A signed index may be negative: the field's address moves into X.
define i16 @fieldSignedIndex(i16 %i) {
; CHECK-LABEL: fieldSignedIndex:
; CHECK:       asl a
; CHECK-NEXT:  clc
; CHECK-NEXT:  adc #rec+50
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda |0x0, x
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

; Nor may a byte index with no constant stay in X alone.
define i8 @signedByte(i16 %i) {
; CHECK-LABEL: signedByte:
; CHECK:       clc
; CHECK-NEXT:  adc #bytes
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda |0x0, x
; CHECK:       rtl
  %s = sext i16 %i to i32
  %p = getelementptr i8, ptr @bytes, i32 %s
  %v = load i8, ptr %p, align 1
  ret i8 %v
}

define void @signedStore(i16 %i, i16 %v) {
; CHECK-LABEL: signedStore:
; CHECK:       adc #tab
; CHECK-NEXT:  tax
; CHECK:       sta |0x0, x
; CHECK:       rtl
  %s = sext i16 %i to i32
  %p = getelementptr i16, ptr @tab, i32 %s
  store i16 %v, ptr %p, align 2
  ret void
}

; Both halves off the one address.
define i32 @signedLong(i16 %i) {
; CHECK-LABEL: signedLong:
; CHECK:       adc #longs
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda |0x0, x
; CHECK:       lda |0x2, x
; CHECK:       rtl
  %s = sext i16 %i to i32
  %p = getelementptr i32, ptr @longs, i32 %s
  %v = load i32, ptr %p, align 2
  ret i32 %v
}

; tab[i - 1]: no far pointer.
define i16 @before(i16 %i) {
; CHECK-LABEL: before:
; CHECK:       adc #tab-2
; CHECK-NEXT:  tax
; CHECK-NEXT:  lda |0x0, x
; CHECK-NOT:   0xbe
; CHECK:       rtl
  %s = sext i16 %i to i32
  %q = getelementptr i8, ptr @tab, i32 -2
  %p = getelementptr i16, ptr %q, i32 %s
  %v = load i16, ptr %p, align 2
  ret i16 %v
}

; An offset far outside the global (loop strength reduction makes them):
; the sum is still taken within the bank.
define i8 @farOffset(i32 %n) {
; CHECK-LABEL: farOffset:
; CHECK:       adc #bytes
; CHECK-NOT:   0xbe
; CHECK:       lda |0x0, x
; CHECK:       rtl
  %q = getelementptr i8, ptr @bytes, i32 -200000
  %p = getelementptr i8, ptr %q, i32 %n
  %v = load i8, ptr %p, align 1
  ret i8 %v
}

; An unsigned byte index is known not to be negative, whichever way round the
; combiner leaves the high half of the address.
define i8 @unsignedByte(i16 %i) {
; CHECK-LABEL: unsignedByte:
; CHECK-NOT:   adc
; CHECK:       tax
; CHECK:       lda bytes, x
; CHECK:       rtl
  %z = zext i16 %i to i32
  %p = getelementptr i8, ptr @bytes, i32 %z
  %v = load i8, ptr %p, align 1
  ret i8 %v
}

; An index zero-extended in another block (W65816IndexSign.cpp).
declare void @f()
define i8 @otherBlock(i16 %i, i1 %c) {
; CHECK-LABEL: otherBlock:
; CHECK-NOT:   adc #bytes
; CHECK:       lda bytes, x
; CHECK:       rtl
entry:
  %z = zext i16 %i to i32
  %p = getelementptr i8, ptr @bytes, i32 %z
  %a = load i8, ptr %p, align 1
  call void @f()
  br i1 %c, label %more, label %done
more:
  %q = getelementptr i8, ptr @bytes, i32 %z
  %b = load i8, ptr %q, align 1
  ret i8 %b
done:
  ret i8 %a
}

; A 32-bit loop counter of a known range.
define i16 @counter() {
; CHECK-LABEL: counter:
; CHECK-NOT:   adc #tab
; CHECK:       lda tab, x
; CHECK:       rtl
entry:
  br label %loop
loop:
  %x = phi i32 [ 2, %entry ], [ %x.next, %loop ]
  %s = phi i16 [ 0, %entry ], [ %s.next, %loop ]
  %p = getelementptr i8, ptr @tab, i32 %x
  %v = load i16, ptr %p, align 2
  call void @f()
  %s.next = add i16 %s, %v
  %x.next = add i32 %x, 2
  %e = icmp eq i32 %x.next, 18
  br i1 %e, label %done, label %loop
done:
  ret i16 %s.next
}
