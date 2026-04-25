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
  // The only Acc16 register is A; copies between A and itself are no-ops.
  // Cross-class copies (e.g. A → X) need TAX/TXA pairs which we don't
  // need yet — bail loudly so we notice when the time comes.
  if (DestReg == SrcReg)
    return;
  if (DestReg == W65816::A && SrcReg == W65816::A)
    return;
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
