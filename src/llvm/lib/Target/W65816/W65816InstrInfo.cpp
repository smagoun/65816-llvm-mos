//===-- W65816InstrInfo.cpp - W65816 Instruction Information --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Skeleton instruction-info implementation.  Real register copy and stack
// spill/reload lowering will be added once the instruction set is described.
//
//===----------------------------------------------------------------------===//

#include "W65816InstrInfo.h"
#include "W65816.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

#define GET_INSTRINFO_CTOR_DTOR
#include "W65816GenInstrInfo.inc"

void W65816InstrInfo::anchor() {}

W65816InstrInfo::W65816InstrInfo(const W65816Subtarget &STI)
    : W65816GenInstrInfo(STI, RI, W65816::ADJCALLSTACKDOWN,
                         W65816::ADJCALLSTACKUP),
      RI() {}

void W65816InstrInfo::copyPhysReg(MachineBasicBlock &MBB,
                                  MachineBasicBlock::iterator I,
                                  const DebugLoc &DL, Register DestReg,
                                  Register SrcReg, bool KillSrc,
                                  bool RenamableDest, bool RenamableSrc) const {
  if (DestReg == SrcReg)
    return;
  // A → X / X → A via TAX / TXA.  Used by i32 return ABI (lo in A, hi
  // in X) and by callers reading split-i32 results.  Both instructions
  // are 16-bit when M=0/X=0; that matches our default mode.
  if (DestReg == W65816::X && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::TAX));
    return;
  }
  if (DestReg == W65816::A && SrcReg == W65816::X) {
    BuildMI(MBB, I, DL, get(W65816::TXA));
    return;
  }
  // A → Y / Y → A via TAY / TYA.  Same M/X width caveat.
  if (DestReg == W65816::Y && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::TAY));
    return;
  }
  if (DestReg == W65816::A && SrcReg == W65816::Y) {
    BuildMI(MBB, I, DL, get(W65816::TYA));
    return;
  }
  llvm_unreachable("W65816: cross-class copyPhysReg not yet implemented");
}

void W65816InstrInfo::storeRegToStackSlot(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI, Register SrcReg,
    bool isKill, int FrameIdx, const TargetRegisterClass *RC, Register VReg,
    MachineInstr::MIFlag Flags) const {
  // STAfi gets eliminated by W65816RegisterInfo::eliminateFrameIndex into
  // a real STA d,S.  Source is implicit A; emit the pseudo with the FI
  // and zero offset.
  DebugLoc DL = MI != MBB.end() ? MI->getDebugLoc() : DebugLoc();
  BuildMI(MBB, MI, DL, get(W65816::STAfi))
      .addReg(SrcReg, getKillRegState(isKill))
      .addFrameIndex(FrameIdx)
      .addImm(0);
}

void W65816InstrInfo::loadRegFromStackSlot(MachineBasicBlock &MBB,
                                           MachineBasicBlock::iterator MI,
                                           Register DestReg, int FrameIdx,
                                           const TargetRegisterClass *RC,
                                           Register VReg, unsigned SubReg,
                                           MachineInstr::MIFlag Flags) const {
  // Mirror image of storeRegToStackSlot: emit LDAfi, which the frame
  // index pass turns into LDA d,S.
  DebugLoc DL = MI != MBB.end() ? MI->getDebugLoc() : DebugLoc();
  BuildMI(MBB, MI, DL, get(W65816::LDAfi), DestReg)
      .addFrameIndex(FrameIdx)
      .addImm(0);
}

Register W65816InstrInfo::isLoadFromStackSlot(const MachineInstr &MI,
                                              int &FrameIndex) const {
  if (MI.getOpcode() != W65816::LDAfi)
    return 0;
  // memfi packs (FrameIndex, offset).  Treat only offset==0 as a true
  // stack-slot load — non-zero offset means we're addressing within
  // the slot (e.g. the high half of an i32 spill), which the generic
  // peephole/CSE machinery doesn't model.
  if (MI.getNumOperands() < 3 || !MI.getOperand(1).isFI() ||
      !MI.getOperand(2).isImm() || MI.getOperand(2).getImm() != 0)
    return 0;
  FrameIndex = MI.getOperand(1).getIndex();
  return MI.getOperand(0).getReg();
}

Register W65816InstrInfo::isStoreToStackSlot(const MachineInstr &MI,
                                             int &FrameIndex) const {
  if (MI.getOpcode() != W65816::STAfi)
    return 0;
  // STAfi: (ins Acc16:$src, memfi:$addr) — op0 is src reg, op1 is
  // FrameIndex, op2 is offset.
  if (MI.getNumOperands() < 3 || !MI.getOperand(1).isFI() ||
      !MI.getOperand(2).isImm() || MI.getOperand(2).getImm() != 0)
    return 0;
  FrameIndex = MI.getOperand(1).getIndex();
  return MI.getOperand(0).getReg();
}

bool W65816InstrInfo::isReMaterializableImpl(const MachineInstr &MI) const {
  // Only LDAfi is gated on this hook.  We declare it
  // isReMaterializable=1 in tablegen so the framework will *consider*
  // re-emitting it instead of spilling, then call back here to confirm.
  // The instruction is safely rematerializable iff it loads from a
  // *fixed* (immutable) frame index — i.e. an arg slot.  Loads from a
  // regular spill slot read a computed value that may not be available
  // at the rematerialization point.
  if (MI.getOpcode() != W65816::LDAfi)
    return TargetInstrInfo::isReMaterializableImpl(MI);

  // Operand 1 is the FrameIndex (operand 0 is the def).
  const MachineOperand &FIOp = MI.getOperand(1);
  if (!FIOp.isFI())
    return false;
  const MachineFrameInfo &MFI = MI.getMF()->getFrameInfo();
  return MFI.isFixedObjectIndex(FIOp.getIndex());
}
