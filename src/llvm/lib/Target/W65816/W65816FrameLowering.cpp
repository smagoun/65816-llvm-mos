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
#include "llvm/IR/Function.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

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

  // Heuristic: scan the function body for any value with i8 type.
  // Captures both signature types and internal i8 ops (e.g. a void
  // function that loads / stores bytes).  An eventual full
  // mode-dependence analysis (the REP/SEP pass) will replace this.
  bool UsesAcc8 = false;
  const Function &F = MF.getFunction();
  auto isI8 = [](Type *T) { return T && T->isIntegerTy(8); };
  if (isI8(F.getReturnType()))
    UsesAcc8 = true;
  for (const Argument &Arg : F.args()) {
    if (isI8(Arg.getType())) {
      UsesAcc8 = true;
      break;
    }
  }
  if (!UsesAcc8) {
    for (const BasicBlock &BB : F) {
      if (UsesAcc8) break;
      for (const Instruction &I : BB) {
        if (isI8(I.getType())) {
          UsesAcc8 = true;
          break;
        }
        for (const Value *Op : I.operands()) {
          if (isI8(Op->getType())) {
            UsesAcc8 = true;
            break;
          }
        }
        if (UsesAcc8) break;
      }
    }
  }
  (void)MRI;

  if (UsesAcc8) {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::REP)).addImm(0x10);
    BuildMI(MBB, MBBI, DL, TII.get(W65816::SEP)).addImm(0x20);
  } else {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::REP)).addImm(0x30);
  }

  // Reserve stack space for locals/spills if any.  Sequence is
  // `TSC ; SEC ; SBC #N ; TCS` to subtract N from S in 16-bit mode.
  // Skipped for i8 functions for now since the stack adjustment uses
  // the 16-bit accumulator (would need a save/restore around it).
  uint64_t StackSize = MF.getFrameInfo().getStackSize();
  if (StackSize > 0 && !UsesAcc8) {
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));
    BuildMI(MBB, MBBI, DL, TII.get(W65816::SEC));
    BuildMI(MBB, MBBI, DL, TII.get(W65816::SBC_Imm16))
        .addImm(StackSize);
    BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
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

  const Function &F = MF.getFunction();
  bool UsesAcc8 = F.getReturnType()->isIntegerTy(8);
  if (!UsesAcc8) {
    for (const Argument &Arg : F.args()) {
      if (Arg.getType()->isIntegerTy(8)) { UsesAcc8 = true; break; }
    }
  }
  if (UsesAcc8) return;  // Cannot 16-bit math while in 8-bit mode.

  BuildMI(MBB, MBBI, DL, TII.get(W65816::TSC));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::CLC));
  BuildMI(MBB, MBBI, DL, TII.get(W65816::ADC_Imm16))
      .addImm(StackSize);
  BuildMI(MBB, MBBI, DL, TII.get(W65816::TCS));
}

MachineBasicBlock::iterator W65816FrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator I) const {
  // Drop ADJCALLSTACKDOWN/UP with no replacement for now.
  return MBB.erase(I);
}
