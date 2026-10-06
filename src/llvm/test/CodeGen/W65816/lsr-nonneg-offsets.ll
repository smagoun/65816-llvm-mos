; Pin: loop strength reduction keeps a pointer that walks an array of
; records at the record's start.  isLegalAddressingMode used to allow any
; signed 16-bit offset, so LSR ran this loop on a pointer to `lastUse`
; and reached `used`, `ptr` and `color` at -4, -3 and -2: each of those
; loads was an i32 add (`adc #0xfffc ; ... adc #0xffff`) and a staging of
; the result into $E0 / $E2, since Y only adds an UNSIGNED offset.  Now
; every field is `ldy #K ; lda [dp],y` off the walking pointer.  (Space
; Taxi's sprite-cache scan.)
;
; RUN: llc -mtriple=w65816 -O2 < %s | FileCheck %s

; CHECK-LABEL: find:
; CHECK-NOT:   adc #0xff{{[0-9a-f]+}}
; CHECK:       ldy #0x0
; CHECK-NEXT:  lda [0x{{[0-9a-f]+}}], y
; CHECK:       ldy #0x1
; CHECK-NEXT:  lda [0x{{[0-9a-f]+}}], y
; CHECK:       ldy #0x2
; CHECK-NEXT:  lda [0x{{[0-9a-f]+}}], y
; CHECK-NOT:   adc #0xff{{[0-9a-f]+}}
; CHECK:       rtl

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"
target triple = "w65816"

define dso_local ptr @find(ptr noundef captures(none) %cache, i8 noundef zeroext %ptr, i8 noundef zeroext %color, i16 noundef zeroext %stamp, i8 noundef zeroext %n) local_unnamed_addr {
entry:
  %cmp25.not = icmp eq i8 %n, 0
  br i1 %cmp25.not, label %cleanup15, label %for.body

for.body:                                         ; preds = %entry, %for.inc
  %k.026 = phi i8 [ %inc, %for.inc ], [ 0, %entry ]
  %idxprom = zext i8 %k.026 to i32
  %arrayidx = getelementptr inbounds nuw [10 x i8], ptr %cache, i32 %idxprom
  %0 = load i8, ptr %arrayidx, align 2
  %tobool.not = icmp eq i8 %0, 0
  br i1 %tobool.not, label %for.inc, label %land.lhs.true

land.lhs.true:                                    ; preds = %for.body
  %ptr4 = getelementptr inbounds nuw i8, ptr %arrayidx, i32 1
  %1 = load i8, ptr %ptr4, align 1
  %cmp7 = icmp eq i8 %1, %ptr
  br i1 %cmp7, label %land.lhs.true9, label %for.inc

land.lhs.true9:                                   ; preds = %land.lhs.true
  %color10 = getelementptr inbounds nuw i8, ptr %arrayidx, i32 2
  %2 = load i8, ptr %color10, align 2
  %cmp13 = icmp eq i8 %2, %color
  br i1 %cmp13, label %cleanup, label %for.inc

cleanup:                                          ; preds = %land.lhs.true9
  %lastUse = getelementptr inbounds nuw i8, ptr %arrayidx, i32 4
  store i16 %stamp, ptr %lastUse, align 2
  %sprite = getelementptr inbounds nuw i8, ptr %arrayidx, i32 6
  %3 = load ptr, ptr %sprite, align 2
  br label %cleanup15

for.inc:                                          ; preds = %land.lhs.true9, %land.lhs.true, %for.body
  %inc = add nuw i8 %k.026, 1
  %exitcond.not = icmp eq i8 %inc, %n
  br i1 %exitcond.not, label %cleanup15, label %for.body

cleanup15:                                        ; preds = %for.inc, %entry, %cleanup
  %retval.2 = phi ptr [ %3, %cleanup ], [ null, %entry ], [ null, %for.inc ]
  ret ptr %retval.2
}



