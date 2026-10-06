; Pin: a function with more hot stack slots than the whole-function IMG
; promotion takes (kMaxHotSlots) still gives its innermost loops their own
; IMG0..7 homes (promoteLoopLocal): the byte-copy loop after twenty live
; accumulators walks both pointers in the direct page (`lda [0xd6], y`,
; `inc 0xd6`) instead of staging them through $E0/$E2 every byte.
; Generated from:
;   unsigned mix(const unsigned *v, unsigned char *d,
;                const unsigned char *s, unsigned n, unsigned m)
;   twenty `aK = v[K]` mixed for n rounds, then `d[k] = s[k]` m times.
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s
; RUN: env W65816_DISABLE_LOOP_HOMES_HOT=1 llc -mtriple=w65816 -O2 < %s | FileCheck %s --check-prefix=OFF

; CHECK-LABEL: mix:
; CHECK:       %for.body80.preheader
; CHECK:       sta 0xd{{[0-9a-e]}}
; CHECK:       %for.body80
; CHECK-NOT:   0xe0
; CHECK:       lda [0xd{{[0-9a-e]}}], y
; CHECK-NOT:   0xe0
; CHECK:       sta [0xd{{[0-9a-e]}}], y
; CHECK-NOT:   0xe0
; CHECK:       inc 0xd{{[0-9a-e]}}
; CHECK:       %for.end86
; OFF-LABEL:   mix:
; OFF:         %for.body80
; OFF:         sta 0xe0
; OFF:         lda [0xe0], y

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S16"

define dso_local i16 @mix(ptr noundef readonly captures(none) %v, ptr noundef writeonly captures(none) %d, ptr noundef readonly captures(none) %s, i16 noundef %n, i16 noundef %m) local_unnamed_addr {
entry:
  %0 = load i16, ptr %v, align 2
  %arrayidx1 = getelementptr inbounds nuw i8, ptr %v, i32 2
  %1 = load i16, ptr %arrayidx1, align 2
  %arrayidx2 = getelementptr inbounds nuw i8, ptr %v, i32 4
  %2 = load i16, ptr %arrayidx2, align 2
  %arrayidx3 = getelementptr inbounds nuw i8, ptr %v, i32 6
  %3 = load i16, ptr %arrayidx3, align 2
  %arrayidx4 = getelementptr inbounds nuw i8, ptr %v, i32 8
  %4 = load i16, ptr %arrayidx4, align 2
  %arrayidx5 = getelementptr inbounds nuw i8, ptr %v, i32 10
  %5 = load i16, ptr %arrayidx5, align 2
  %arrayidx6 = getelementptr inbounds nuw i8, ptr %v, i32 12
  %6 = load i16, ptr %arrayidx6, align 2
  %arrayidx7 = getelementptr inbounds nuw i8, ptr %v, i32 14
  %7 = load i16, ptr %arrayidx7, align 2
  %arrayidx8 = getelementptr inbounds nuw i8, ptr %v, i32 16
  %8 = load i16, ptr %arrayidx8, align 2
  %arrayidx9 = getelementptr inbounds nuw i8, ptr %v, i32 18
  %9 = load i16, ptr %arrayidx9, align 2
  %arrayidx10 = getelementptr inbounds nuw i8, ptr %v, i32 20
  %10 = load i16, ptr %arrayidx10, align 2
  %arrayidx11 = getelementptr inbounds nuw i8, ptr %v, i32 22
  %11 = load i16, ptr %arrayidx11, align 2
  %arrayidx12 = getelementptr inbounds nuw i8, ptr %v, i32 24
  %12 = load i16, ptr %arrayidx12, align 2
  %arrayidx13 = getelementptr inbounds nuw i8, ptr %v, i32 26
  %13 = load i16, ptr %arrayidx13, align 2
  %arrayidx14 = getelementptr inbounds nuw i8, ptr %v, i32 28
  %14 = load i16, ptr %arrayidx14, align 2
  %arrayidx15 = getelementptr inbounds nuw i8, ptr %v, i32 30
  %15 = load i16, ptr %arrayidx15, align 2
  %arrayidx16 = getelementptr inbounds nuw i8, ptr %v, i32 32
  %16 = load i16, ptr %arrayidx16, align 2
  %arrayidx17 = getelementptr inbounds nuw i8, ptr %v, i32 34
  %17 = load i16, ptr %arrayidx17, align 2
  %arrayidx18 = getelementptr inbounds nuw i8, ptr %v, i32 36
  %18 = load i16, ptr %arrayidx18, align 2
  %arrayidx19 = getelementptr inbounds nuw i8, ptr %v, i32 38
  %19 = load i16, ptr %arrayidx19, align 2
  %cmp189.not = icmp eq i16 %n, 0
  br i1 %cmp189.not, label %for.cond78.preheader, label %for.body

for.cond78.preheader:                             ; preds = %for.body, %entry
  %a0.0.lcssa = phi i16 [ %0, %entry ], [ %add20, %for.body ]
  %a1.0.lcssa = phi i16 [ %1, %entry ], [ %add23, %for.body ]
  %a2.0.lcssa = phi i16 [ %2, %entry ], [ %add26, %for.body ]
  %a3.0.lcssa = phi i16 [ %3, %entry ], [ %add29, %for.body ]
  %a4.0.lcssa = phi i16 [ %4, %entry ], [ %add32, %for.body ]
  %a5.0.lcssa = phi i16 [ %5, %entry ], [ %add35, %for.body ]
  %a6.0.lcssa = phi i16 [ %6, %entry ], [ %add38, %for.body ]
  %a7.0.lcssa = phi i16 [ %7, %entry ], [ %add41, %for.body ]
  %a8.0.lcssa = phi i16 [ %8, %entry ], [ %add44, %for.body ]
  %a9.0.lcssa = phi i16 [ %9, %entry ], [ %add47, %for.body ]
  %a10.0.lcssa = phi i16 [ %10, %entry ], [ %add50, %for.body ]
  %a11.0.lcssa = phi i16 [ %11, %entry ], [ %add53, %for.body ]
  %a12.0.lcssa = phi i16 [ %12, %entry ], [ %add56, %for.body ]
  %a13.0.lcssa = phi i16 [ %13, %entry ], [ %add59, %for.body ]
  %a14.0.lcssa = phi i16 [ %14, %entry ], [ %add62, %for.body ]
  %a15.0.lcssa = phi i16 [ %15, %entry ], [ %add65, %for.body ]
  %a16.0.lcssa = phi i16 [ %16, %entry ], [ %add68, %for.body ]
  %a17.0.lcssa = phi i16 [ %17, %entry ], [ %add71, %for.body ]
  %a18.0.lcssa = phi i16 [ %18, %entry ], [ %add74, %for.body ]
  %a19.0.lcssa = phi i16 [ %19, %entry ], [ %add77, %for.body ]
  %cmp79230.not = icmp eq i16 %m, 0
  br i1 %cmp79230.not, label %for.end86, label %for.body80

for.body:                                         ; preds = %entry, %for.body
  %k.0210 = phi i16 [ %inc, %for.body ], [ 0, %entry ]
  %a19.0209 = phi i16 [ %add77, %for.body ], [ %19, %entry ]
  %a18.0208 = phi i16 [ %add74, %for.body ], [ %18, %entry ]
  %a17.0207 = phi i16 [ %add71, %for.body ], [ %17, %entry ]
  %a16.0206 = phi i16 [ %add68, %for.body ], [ %16, %entry ]
  %a15.0205 = phi i16 [ %add65, %for.body ], [ %15, %entry ]
  %a14.0204 = phi i16 [ %add62, %for.body ], [ %14, %entry ]
  %a13.0203 = phi i16 [ %add59, %for.body ], [ %13, %entry ]
  %a12.0202 = phi i16 [ %add56, %for.body ], [ %12, %entry ]
  %a11.0201 = phi i16 [ %add53, %for.body ], [ %11, %entry ]
  %a10.0200 = phi i16 [ %add50, %for.body ], [ %10, %entry ]
  %a9.0199 = phi i16 [ %add47, %for.body ], [ %9, %entry ]
  %a8.0198 = phi i16 [ %add44, %for.body ], [ %8, %entry ]
  %a7.0197 = phi i16 [ %add41, %for.body ], [ %7, %entry ]
  %a6.0196 = phi i16 [ %add38, %for.body ], [ %6, %entry ]
  %a5.0195 = phi i16 [ %add35, %for.body ], [ %5, %entry ]
  %a4.0194 = phi i16 [ %add32, %for.body ], [ %4, %entry ]
  %a3.0193 = phi i16 [ %add29, %for.body ], [ %3, %entry ]
  %a2.0192 = phi i16 [ %add26, %for.body ], [ %2, %entry ]
  %a1.0191 = phi i16 [ %add23, %for.body ], [ %1, %entry ]
  %a0.0190 = phi i16 [ %add20, %for.body ], [ %0, %entry ]
  %mul = mul i16 %a0.0190, 3
  %add = add i16 %mul, %a1.0191
  %add20 = add i16 %add, %k.0210
  %mul21 = mul i16 %a1.0191, 3
  %add22 = add i16 %mul21, %a2.0192
  %add23 = add i16 %add22, %k.0210
  %mul24 = mul i16 %a2.0192, 3
  %add25 = add i16 %mul24, %a3.0193
  %add26 = add i16 %add25, %k.0210
  %mul27 = mul i16 %a3.0193, 3
  %add28 = add i16 %mul27, %a4.0194
  %add29 = add i16 %add28, %k.0210
  %mul30 = mul i16 %a4.0194, 3
  %add31 = add i16 %mul30, %a5.0195
  %add32 = add i16 %add31, %k.0210
  %mul33 = mul i16 %a5.0195, 3
  %add34 = add i16 %mul33, %a6.0196
  %add35 = add i16 %add34, %k.0210
  %mul36 = mul i16 %a6.0196, 3
  %add37 = add i16 %mul36, %a7.0197
  %add38 = add i16 %add37, %k.0210
  %mul39 = mul i16 %a7.0197, 3
  %add40 = add i16 %mul39, %a8.0198
  %add41 = add i16 %add40, %k.0210
  %mul42 = mul i16 %a8.0198, 3
  %add43 = add i16 %mul42, %a9.0199
  %add44 = add i16 %add43, %k.0210
  %mul45 = mul i16 %a9.0199, 3
  %add46 = add i16 %mul45, %a10.0200
  %add47 = add i16 %add46, %k.0210
  %mul48 = mul i16 %a10.0200, 3
  %add49 = add i16 %mul48, %a11.0201
  %add50 = add i16 %add49, %k.0210
  %mul51 = mul i16 %a11.0201, 3
  %add52 = add i16 %mul51, %a12.0202
  %add53 = add i16 %add52, %k.0210
  %mul54 = mul i16 %a12.0202, 3
  %add55 = add i16 %mul54, %a13.0203
  %add56 = add i16 %add55, %k.0210
  %mul57 = mul i16 %a13.0203, 3
  %add58 = add i16 %mul57, %a14.0204
  %add59 = add i16 %add58, %k.0210
  %mul60 = mul i16 %a14.0204, 3
  %add61 = add i16 %mul60, %a15.0205
  %add62 = add i16 %add61, %k.0210
  %mul63 = mul i16 %a15.0205, 3
  %add64 = add i16 %mul63, %a16.0206
  %add65 = add i16 %add64, %k.0210
  %mul66 = mul i16 %a16.0206, 3
  %add67 = add i16 %mul66, %a17.0207
  %add68 = add i16 %add67, %k.0210
  %mul69 = mul i16 %a17.0207, 3
  %add70 = add i16 %mul69, %a18.0208
  %add71 = add i16 %add70, %k.0210
  %mul72 = mul i16 %a18.0208, 3
  %add73 = add i16 %mul72, %a19.0209
  %add74 = add i16 %add73, %k.0210
  %mul75 = mul i16 %a19.0209, 3
  %add76 = add i16 %k.0210, %mul75
  %add77 = add i16 %add76, %add20
  %inc = add nuw i16 %k.0210, 1
  %exitcond.not = icmp eq i16 %inc, %n
  br i1 %exitcond.not, label %for.cond78.preheader, label %for.body

for.body80:                                       ; preds = %for.cond78.preheader, %for.body80
  %k.1231 = phi i16 [ %inc85, %for.body80 ], [ 0, %for.cond78.preheader ]
  %idxprom = zext i16 %k.1231 to i32
  %arrayidx81 = getelementptr inbounds nuw i8, ptr %s, i32 %idxprom
  %20 = load i8, ptr %arrayidx81, align 1
  %arrayidx83 = getelementptr inbounds nuw i8, ptr %d, i32 %idxprom
  store i8 %20, ptr %arrayidx83, align 1
  %inc85 = add nuw i16 %k.1231, 1
  %exitcond232.not = icmp eq i16 %inc85, %m
  br i1 %exitcond232.not, label %for.end86, label %for.body80

for.end86:                                        ; preds = %for.body80, %for.cond78.preheader
  %xor = xor i16 %a1.0.lcssa, %a0.0.lcssa
  %xor87 = xor i16 %xor, %a2.0.lcssa
  %xor88 = xor i16 %xor87, %a3.0.lcssa
  %xor89 = xor i16 %xor88, %a4.0.lcssa
  %xor90 = xor i16 %xor89, %a5.0.lcssa
  %xor91 = xor i16 %xor90, %a6.0.lcssa
  %xor92 = xor i16 %xor91, %a7.0.lcssa
  %xor93 = xor i16 %xor92, %a8.0.lcssa
  %xor94 = xor i16 %xor93, %a9.0.lcssa
  %xor95 = xor i16 %xor94, %a10.0.lcssa
  %xor96 = xor i16 %xor95, %a11.0.lcssa
  %xor97 = xor i16 %xor96, %a12.0.lcssa
  %xor98 = xor i16 %xor97, %a13.0.lcssa
  %xor99 = xor i16 %xor98, %a14.0.lcssa
  %xor100 = xor i16 %xor99, %a15.0.lcssa
  %xor101 = xor i16 %xor100, %a16.0.lcssa
  %xor102 = xor i16 %xor101, %a17.0.lcssa
  %xor103 = xor i16 %xor102, %a18.0.lcssa
  %xor104 = xor i16 %xor103, %a19.0.lcssa
  ret i16 %xor104
}



