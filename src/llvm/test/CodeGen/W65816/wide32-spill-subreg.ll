; Pin: a VIRTUAL Wide32 register (one W65816LowerWide32 could not split:
; the pointer PHIs of a loop nest) spills and reloads both halves, by
; sub-register.  load/storeRegToStackSlot took a virtual register for the
; unpaired-physreg case and moved the low half only (`STAfi $a` /
; `%n:wide32 = COPY $a`), so a reloaded pointer kept whatever bank its
; register pair last held, and the reload went through A behind the
; allocator's back.  CoreMark's core_list_mergesort (this function) walked
; off its list once its loop exits got blocks of their own; with the old
; code that only happened to work.
;
; The reload of a pointer into an IMG pair goes through A, which it keeps
; (PHA ... PLA) where A may still be read after it: spill-a-live.mir pins
; that.
;
; RUN: llc -mtriple=w65816 -O2 -stop-after=greedy -o - < %s | FileCheck %s

; CHECK-LABEL: name: core_list_mergesort
; CHECK-NOT:   wide32 = COPY $a
; CHECK:       STAfi %{{[0-9]+}}.sub_lo, %stack.[[S:[0-9]+]], 0
; CHECK-NEXT:  STAfi %{{[0-9]+}}.sub_hi, %stack.[[S]], 2
; CHECK-NOT:   wide32 = COPY $a
; CHECK:       undef %[[R:[0-9]+]].sub_hi:wide32 = LDAfi %stack.{{[0-9]+}}, 2
; CHECK-NEXT:  %[[R]].sub_lo:wide32 = LDAfi %stack.{{[0-9]+}}, 0
; CHECK-NOT:   wide32 = COPY $a

target datalayout = "e-m:e-p:32:16-i16:16-i32:16-i64:16-f32:16-f64:16-a:8-n8:16-S8"
target triple = "w65816"

%struct.list_data_s = type { i16, i16 }

define dso_local ptr @core_list_mergesort(ptr noundef %list, ptr noundef readonly captures(none) %cmp, ptr noundef %res) local_unnamed_addr {
entry:
  br label %while.cond

while.cond:                                       ; preds = %while.end37, %entry
  %list.addr.0 = phi ptr [ %list, %entry ], [ %list.addr.2.ph, %while.end37 ]
  %insize.0 = phi i32 [ 1, %entry ], [ %mul, %while.end37 ]
  call void @llvm.assume(i1 true) [ "nonnull"(ptr %list.addr.0) ]
  %cmp374 = icmp sgt i32 %insize.0, 0
  br label %while.body2

while.cond1.loopexit:                             ; preds = %lor.rhs
  %tobool.not = icmp eq ptr %q.2, null
  br i1 %tobool.not, label %while.end37, label %while.body2

while.body2:                                      ; preds = %while.cond, %while.cond1.loopexit
  %nmerges.085 = phi i32 [ 0, %while.cond ], [ %inc, %while.cond1.loopexit ]
  %tail.084 = phi ptr [ null, %while.cond ], [ %tail.1, %while.cond1.loopexit ]
  %p.083 = phi ptr [ %list.addr.0, %while.cond ], [ %q.2, %while.cond1.loopexit ]
  %list.addr.182 = phi ptr [ null, %while.cond ], [ %list.addr.2.ph, %while.cond1.loopexit ]
  %inc = add nuw nsw i32 %nmerges.085, 1
  br i1 %cmp374, label %for.body, label %while.cond7.preheader

for.cond:                                         ; preds = %for.body
  %cmp3 = icmp slt i32 %inc6, %insize.0
  br i1 %cmp3, label %for.body, label %while.cond7.preheader

for.body:                                         ; preds = %while.body2, %for.cond
  %i.077 = phi i32 [ %inc6, %for.cond ], [ 0, %while.body2 ]
  %q.075 = phi ptr [ %0, %for.cond ], [ %p.083, %while.body2 ]
  %inc6 = add nuw nsw i32 %i.077, 1
  %0 = load ptr, ptr %q.075, align 2
  %tobool5.not = icmp eq ptr %0, null
  br i1 %tobool5.not, label %while.cond7.preheader, label %for.cond

while.cond7.preheader:                            ; preds = %for.cond, %for.body, %while.body2
  %q.2.ph = phi ptr [ %p.083, %while.body2 ], [ %0, %for.cond ], [ null, %for.body ]
  %psize.2.ph = phi i32 [ 0, %while.body2 ], [ %inc6, %for.body ], [ %inc6, %for.cond ]
  br label %while.cond7.outer

while.cond7.outer:                                ; preds = %if.end31, %while.cond7.preheader
  %list.addr.2.ph = phi ptr [ %list.addr.182, %while.cond7.preheader ], [ %e.0, %if.end31 ]
  %p.1.ph = phi ptr [ %p.083, %while.cond7.preheader ], [ %p.2, %if.end31 ]
  %q.2.ph88 = phi ptr [ %q.2.ph, %while.cond7.preheader ], [ %q.3, %if.end31 ]
  %tail.1.ph = phi ptr [ %tail.084, %while.cond7.preheader ], [ %e.0, %if.end31 ]
  %psize.2.ph89 = phi i32 [ %psize.2.ph, %while.cond7.preheader ], [ %psize.3, %if.end31 ]
  %qsize.0.ph = phi i32 [ %insize.0, %while.cond7.preheader ], [ %qsize.1, %if.end31 ]
  br label %while.cond7

while.cond7:                                      ; preds = %while.cond7.outer, %if.then33
  %p.1 = phi ptr [ %p.2, %if.then33 ], [ %p.1.ph, %while.cond7.outer ]
  %q.2 = phi ptr [ %q.3, %if.then33 ], [ %q.2.ph88, %while.cond7.outer ]
  %tail.1 = phi ptr [ %e.0, %if.then33 ], [ %tail.1.ph, %while.cond7.outer ]
  %psize.2 = phi i32 [ %psize.3, %if.then33 ], [ %psize.2.ph89, %while.cond7.outer ]
  %qsize.0 = phi i32 [ %qsize.1, %if.then33 ], [ %qsize.0.ph, %while.cond7.outer ]
  %cmp8 = icmp sgt i32 %psize.2, 0
  br i1 %cmp8, label %if.else, label %lor.rhs

lor.rhs:                                          ; preds = %while.cond7
  %cmp9 = icmp sgt i32 %qsize.0, 0
  %tobool10 = icmp ne ptr %q.2, null
  %1 = select i1 %cmp9, i1 %tobool10, i1 false
  br i1 %1, label %while.body11, label %while.cond1.loopexit

while.body11:                                     ; preds = %lor.rhs
  %cmp12 = icmp eq i32 %psize.2, 0
  br i1 %cmp12, label %if.then13, label %if.else

if.then13:                                        ; preds = %while.body11
  %2 = load ptr, ptr %q.2, align 2
  %dec = add nsw i32 %qsize.0, -1
  br label %if.end31

if.else:                                          ; preds = %while.cond7, %while.body11
  %cmp15 = icmp ne i32 %qsize.0, 0
  %tobool16 = icmp ne ptr %q.2, null
  %or.cond = select i1 %cmp15, i1 %tobool16, i1 false
  br i1 %or.cond, label %if.else20, label %if.then17

if.then17:                                        ; preds = %if.else
  %3 = load ptr, ptr %p.1, align 2
  %dec19 = add nsw i32 %psize.2, -1
  br label %if.end31

if.else20:                                        ; preds = %if.else
  %info = getelementptr inbounds nuw i8, ptr %p.1, i32 4
  %4 = load ptr, ptr %info, align 2
  %info21 = getelementptr inbounds nuw i8, ptr %q.2, i32 4
  %5 = load ptr, ptr %info21, align 2
  %call = tail call i32 %cmp(ptr noundef %4, ptr noundef %5, ptr noundef %res)
  %cmp22 = icmp slt i32 %call, 1
  br i1 %cmp22, label %if.then23, label %if.else26

if.then23:                                        ; preds = %if.else20
  %6 = load ptr, ptr %p.1, align 2
  %dec25 = add nsw i32 %psize.2, -1
  br label %if.end31

if.else26:                                        ; preds = %if.else20
  %7 = load ptr, ptr %q.2, align 2
  %dec28 = add nsw i32 %qsize.0, -1
  br label %if.end31

if.end31:                                         ; preds = %if.then17, %if.else26, %if.then23, %if.then13
  %p.2 = phi ptr [ %p.1, %if.then13 ], [ %6, %if.then23 ], [ %p.1, %if.else26 ], [ %3, %if.then17 ]
  %q.3 = phi ptr [ %2, %if.then13 ], [ %q.2, %if.then23 ], [ %7, %if.else26 ], [ %q.2, %if.then17 ]
  %e.0 = phi ptr [ %q.2, %if.then13 ], [ %p.1, %if.then23 ], [ %q.2, %if.else26 ], [ %p.1, %if.then17 ]
  %psize.3 = phi i32 [ 0, %if.then13 ], [ %dec25, %if.then23 ], [ %psize.2, %if.else26 ], [ %dec19, %if.then17 ]
  %qsize.1 = phi i32 [ %dec, %if.then13 ], [ %qsize.0, %if.then23 ], [ %dec28, %if.else26 ], [ %qsize.0, %if.then17 ]
  %tobool32.not = icmp eq ptr %tail.1, null
  br i1 %tobool32.not, label %while.cond7.outer, label %if.then33

if.then33:                                        ; preds = %if.end31
  store ptr %e.0, ptr %tail.1, align 2
  br label %while.cond7

while.end37:                                      ; preds = %while.cond1.loopexit
  store ptr null, ptr %tail.1, align 2
  %cmp39 = icmp eq i32 %nmerges.085, 0
  %mul = shl nsw i32 %insize.0, 1
  br i1 %cmp39, label %if.then40, label %while.cond

if.then40:                                        ; preds = %while.end37
  ret ptr %list.addr.2.ph
}

