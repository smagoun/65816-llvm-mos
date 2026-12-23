; Compiles at all.  Two values want A in %b1: one is copied, shifted and
; stored, the other goes on.  Every two-address instruction starts a segment
; of the live range, all of them tiny, and CalcSpillWeights took such a range
; for one that cannot be spilled: "ran out of registers during register
; allocation".  See patches/0010-regalloc-spill-two-address-chains.patch.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: llc -mtriple=w65816 -O2 -regalloc=basic < %s | FileCheck %s

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"

@g1 = global i16 40, align 2
@a2 = global [16 x i8] zeroinitializer, align 1
@g3 = global i32 320, align 2

; CHECK-LABEL: f0:
; CHECK:       rtl
define void @f0(i32 %a, i32 %b) {
entry:
  %c = icmp slt i32 %b, 10
  br i1 %c, label %join, label %b1

b1:
  %l1 = load volatile i16, ptr @g1, align 2
  %l2 = load volatile i16, ptr @g1, align 2
  %l3 = load volatile i16, ptr @g1, align 2
  %o = or i16 %l3, 256
  %oe = sext i16 %o to i32
  br label %join

join:
  %p = phi i32 [ %oe, %b1 ], [ 0, %entry ]
  %i = and i32 %b, 15
  %q = getelementptr inbounds nuw i8, ptr @a2, i32 %i
  %v = load i8, ptr %q, align 1
  %ve = sext i8 %v to i16
  %x = xor i16 %ve, 512
  %xe = sext i16 %x to i32
  %d = sub nsw i32 %a, %xe
  %r = or i32 %d, %p
  store i32 %r, ptr @g3, align 2
  ret void
}
