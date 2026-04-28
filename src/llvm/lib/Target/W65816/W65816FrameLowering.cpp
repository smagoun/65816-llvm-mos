//===-- W65816FrameLowering.cpp - W65816 Frame Information ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Skeleton frame lowering.  The 65816 stack grows downward and has a 1-byte
// alignment; prologue and epilogue emission will be implemented alongside
// the full calling convention.
//
//===----------------------------------------------------------------------===//

#include "W65816FrameLowering.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

// "Wide" = needs to live in a 16-bit register at some point during the
// function body.  i8 and i1 are fine in 8-bit M.  Pointer operands that
// are constant addresses (globals, externs) are fine too — they're
// immediate operands of LDA/STA, not values held in A.  A non-constant
// pointer (function arg, computed value) does need to sit in A as 16
// bits for stack-relative-indirect addressing.
static bool isWideTyForMode(Type *T, const llvm::Value *V) {
  if (!T || T->isVoidTy()) return false;
  if (T->isIntegerTy(8) || T->isIntegerTy(1)) return false;
  if (T->isPointerTy() && V && (isa<GlobalValue>(V) || isa<Constant>(V)))
    return false;
  return true;
}

// Some IR ops, even when their visible types are all i8, lower to
// sequences that need 16-bit M during execution: signed compares (via
// SEXT to i16 + cmp), variable shifts (libcall via i16-promoted args),
// constant shifts > 4 (also routed through i16 via LowerShift), and
// any sext of an i8 (synthesized as a SELECT_CC with i16 mask ops).
// Detect those here so the prologue picks 16-bit M up front.
static bool instrLowersToWide(const Instruction &I) {
  if (auto *Cmp = dyn_cast<ICmpInst>(&I)) {
    if (Cmp->isSigned() &&
        Cmp->getOperand(0)->getType()->isIntegerTy(8))
      return true;
  }
  if (isa<SExtInst>(&I) &&
      I.getOperand(0)->getType()->isIntegerTy(8))
    return true;
  unsigned Op = I.getOpcode();
  if ((Op == Instruction::Shl || Op == Instruction::LShr ||
       Op == Instruction::AShr) &&
      I.getType()->isIntegerTy(8))
    return true;
  return false;
}

W65816FrameLowering::W65816FrameLowering(const W65816Subtarget &STI)
    : TargetFrameLowering(TargetFrameLowering::StackGrowsDown, Align(1), 0,
                          Align(1)) {}

bool W65816FrameLowering::hasFPImpl(const MachineFunction &MF) const {
  // The 65816 has no native frame pointer — direct page would be the
  // logical home for one but we don't reserve it.  Return false so
  // every function uses pure stack-relative addressing for locals.
  // Variable-size objects (alloca with non-constant size) and
  // frameaddress() intrinsics will need a real FP eventually.
  return false;
}

bool W65816FrameLowering::hasReservedCallFrame(const MachineFunction &MF) const {
  return !MF.getFrameInfo().hasVarSizedObjects();
}

void W65816FrameLowering::emitPrologue(MachineFunction &MF,
                                       MachineBasicBlock &MBB) const {
  // Pick canonical mode based on whether the function uses any 8-bit
  // accumulator values.  Pure-i16 functions get REP #$30 (16-bit M+X);
  // any-i8 functions get REP #$10 + SEP #$20 (16-bit X, 8-bit A).
  // This is a coarse heuristic until the REP/SEP scheduling pass
  // (design doc §3.3) can insert mode transitions per-region.
  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  MachineBasicBlock::iterator MBBI = MBB.begin();
  DebugLoc DL;

  // Heuristic: choose 8-bit M (REP #$10 + SEP #$20) only for "pure-i8"
  // functions — those whose signature and body use no type wider than
  // i8 (no i16 ops, no pointers).  Any wider type forces 16-bit M
  // (REP #$30) since pointer dereferences and stack-relative addressing
  // need M=1 to load/store 16 bits at a time.  In 16-bit M functions,
  // individual i8 ops are wrapped with SEP/REP at the pseudo level.
  // A future REP/SEP scheduling pass (design doc 3.3) will replace
  // this whole-function decision with a per-region one.
  const Function &F = MF.getFunction();
  bool HasWide = isWideTyForMode(F.getReturnType(), nullptr);
  for (const Argument &Arg : F.args()) {
    if (isWideTyForMode(Arg.getType(), &Arg)) { HasWide = true; break; }
  }
  if (!HasWide) {
    for (const BasicBlock &BB : F) {
      if (HasWide) break;
      for (const Instruction &I : BB) {
        if (isWideTyForMode(I.getType(), &I)) { HasWide = true; break; }
        if (instrLowersToWide(I)) { HasWide = true; break; }
        for (const Value *Op : I.operands()) {
          if (isWideTyForMode(Op->getType(), Op)) { HasWide = true; break; }
        }
        if (HasWide) break;
      }
    }
  }
  bool UsesAcc8 = !HasWide;
  (void)MRI;

  if (UsesAcc8) {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::REP)).addImm(0x10);
    BuildMI(MBB, MBBI, DL, TII.get(W65816::SEP)).addImm(0x20);
  } else {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::REP)).addImm(0x30);
  }

  // Reserve stack space for locals/spills.
  //
  // Critical: arg0 lives in A on entry, so the prologue MUST NOT
  // clobber A.  The naive `TSC; SEC; SBC #N; TCS` sequence destroys A
  // (TSC overwrites A with SP) — used to silently corrupt arg0 in
  // every function with a stack frame, until this fix.
  //
  // Strategy (16-bit M):
  //   - Small frames (N <= 14 bytes): use N/2 `PHA` instructions.  PHA
  //     pushes A's value (whatever it is — including arg0) and only
  //     decrements S.  A is not modified.  N/2 bytes of code per call.
  //     Side-effect: the bytes pushed contain copies of arg0; the body's
  //     regalloc-inserted spills may overwrite them, which is fine.
  //   - Larger frames: TAY/TSC/.../TYA — 8 bytes total, preserves A
  //     through Y as a temporary.  Y is caller-saved by our (loose) ABI.
  //
  // Strategy (8-bit M): PHA in 8-bit M pushes 1 byte, so N PHAs for
  // N bytes.  Without this, spills land on top of the return address
  // and corrupt it (was a latent silent crash for 8-bit M functions
  // that needed any spilling).
  uint64_t StackSize = MF.getFrameInfo().getStackSize();
  if (StackSize > 0) {
    if (UsesAcc8) {
      // 8-bit M: 1 PHA per byte.  Preserves A.
      for (uint64_t i = 0; i < StackSize; ++i)
        BuildMI(MBB, MBBI, DL, TII.get(W65816::PHA));
    } else if (StackSize <= 14 && (StackSize % 2) == 0) {
      // 16-bit M, small frame: N/2 PHAs.  Preserves A.
      for (uint64_t i = 0; i < StackSize / 2; ++i)
        BuildMI(MBB, MBBI, DL, TII.get(W65816::PHA));
    } else {
      // 16-bit M, larger frame: TAY/TSC/.../TYA bracket.  Preserves A
      // via Y as a temp.
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::SEC));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::SBC_Imm16))
          .addImm(StackSize);
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
      BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));
    }
  }
}

void W65816FrameLowering::emitEpilogue(MachineFunction &MF,
                                       MachineBasicBlock &MBB) const {
  // Mirror image of the prologue: release any reserved frame bytes
  // before the RTL.
  uint64_t StackSize = MF.getFrameInfo().getStackSize();
  if (StackSize == 0)
    return;

  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();
  MachineBasicBlock::iterator MBBI = MBB.getLastNonDebugInstr();
  // Insert before the terminator (the return).
  DebugLoc DL = MBBI != MBB.end() ? MBBI->getDebugLoc() : DebugLoc();

  // Mirror the prologue's pure-i8 detection: skip the 16-bit stack
  // adjustment only if the function ran in 8-bit M (no wide types
  // anywhere).
  const Function &F = MF.getFunction();
  bool HasWide = isWideTyForMode(F.getReturnType(), nullptr);
  if (!HasWide) {
    for (const Argument &Arg : F.args()) {
      if (isWideTyForMode(Arg.getType(), &Arg)) { HasWide = true; break; }
    }
  }
  if (!HasWide) {
    for (const BasicBlock &BB : F) {
      if (HasWide) break;
      for (const Instruction &I : BB) {
        if (isWideTyForMode(I.getType(), &I)) { HasWide = true; break; }
        if (instrLowersToWide(I)) { HasWide = true; break; }
        for (const Value *Op : I.operands()) {
          if (isWideTyForMode(Op->getType(), Op)) { HasWide = true; break; }
        }
        if (HasWide) break;
      }
    }
  }
  // 8-bit M epilogue.  Save A in Y(low) via TAY, pop N bytes via N
  // PLAs (each pops 1 byte in 8-bit M), restore A via TYA.  Y is
  // caller-saved by our ABI so we can use it freely.  Total cost:
  // N + 2 bytes per epilogue.
  if (!HasWide) {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));   // save A in Y
    for (uint64_t i = 0; i < StackSize; ++i)
      BuildMI(MBB, MBBI, DL, TII.get(W65816::PLA)); // pop frame bytes
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));   // restore A from Y
    return;
  }

  // 16-bit M epilogue.  Mirror the prologue: A holds the return value
  // at this point and MUST be preserved.  Small frames release via
  // N/2 PLY (pop into Y, discard); larger frames use
  // TAY/TSC/CLC/ADC #N/TCS/TYA.
  if (StackSize <= 14 && (StackSize % 2) == 0) {
    for (uint64_t i = 0; i < StackSize / 2; ++i)
      BuildMI(MBB, MBBI, DL, TII.get(W65816::PLY));
    return;
  }
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TAY));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::CLC));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::ADC_Imm16))
      .addImm(StackSize);
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TYA));
}

MachineBasicBlock::iterator W65816FrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator I) const {
  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();

  // ADJCALLSTACKDOWN does nothing — we push args via PUSH16/PHA which
  // implicitly decrements SP, so no separate adjustment is needed.
  // ADJCALLSTACKUP releases all the pushed bytes after a call.
  //
  // Critical: A holds the callee's return value here, so this MUST NOT
  // clobber A.  The naive `tsc;clc;adc #N;tcs` does (TSC overwrites A),
  // which silently corrupts every call's return value.  Same fix as the
  // epilogue: small N via PLY (clobbers Y, preserves A); larger N via
  // TAY/.../TYA bracket.
  if (I->getOpcode() == W65816::ADJCALLSTACKUP) {
    int N = I->getOperand(0).getImm();
    if (N > 0) {
      DebugLoc DL = I->getDebugLoc();
      if (N <= 14 && (N % 2) == 0) {
        for (int i = 0; i < N / 2; ++i)
          BuildMI(MBB, I, DL, TII.get(W65816::PLY));
      } else {
        BuildMI(MBB, I, DL, TII.get(W65816::TAY));
        BuildMI(MBB, I, DL, TII.get(W65816::TSC));
        BuildMI(MBB, I, DL, TII.get(W65816::CLC));
        BuildMI(MBB, I, DL, TII.get(W65816::ADC_Imm16)).addImm(N);
        BuildMI(MBB, I, DL, TII.get(W65816::TCS));
        BuildMI(MBB, I, DL, TII.get(W65816::TYA));
      }
    }
  }
  return MBB.erase(I);
}
