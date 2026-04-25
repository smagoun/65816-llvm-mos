//===-- W65816RegisterInfo.cpp - W65816 Register Information --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Skeleton implementation of the W65816 register info.  The callee-saved
// register list, reserved set and frame-index elimination logic are
// deliberately minimal; they will be fleshed out alongside frame lowering.
//
//===----------------------------------------------------------------------===//

#include "W65816RegisterInfo.h"
#include "W65816.h"
#include "W65816FrameLowering.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-reg-info"

#define GET_REGINFO_TARGET_DESC
#include "W65816GenRegisterInfo.inc"

W65816RegisterInfo::W65816RegisterInfo() : W65816GenRegisterInfo(W65816::PC) {}

const MCPhysReg *
W65816RegisterInfo::getCalleeSavedRegs(const MachineFunction *MF) const {
  // The 65816 C calling convention preserves DP and DBR across calls.
  static const MCPhysReg CalleeSavedRegs[] = {W65816::DP, W65816::DBR, 0};
  return CalleeSavedRegs;
}

BitVector W65816RegisterInfo::getReservedRegs(const MachineFunction &MF) const {
  BitVector Reserved(getNumRegs());

  // SP, PC, P, PBR and DBR are all special-purpose registers the allocator
  // must never pick.  DP is allocatable in principle but is treated as
  // reserved for the skeleton until direct-page management lands.
  Reserved.set(W65816::SP);
  Reserved.set(W65816::PC);
  Reserved.set(W65816::P);
  Reserved.set(W65816::PBR);
  Reserved.set(W65816::DBR);
  Reserved.set(W65816::DP);

  return Reserved;
}

const TargetRegisterClass *
W65816RegisterInfo::getPointerRegClass(unsigned Kind) const {
  return &W65816::PtrRegsRegClass;
}

bool W65816RegisterInfo::eliminateFrameIndex(MachineBasicBlock::iterator II,
                                             int SPAdj, unsigned FIOperandNum,
                                             RegScavenger *RS) const {
  MachineInstr &MI = *II;
  MachineFunction &MF = *MI.getParent()->getParent();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const W65816InstrInfo &TII = *MF.getSubtarget<W65816Subtarget>().getInstrInfo();

  unsigned Opc = MI.getOpcode();
  unsigned NewOpc = 0;
  bool NeedsCarryPrefix = false;
  bool IsSub = false;
  switch (Opc) {
  case W65816::LDAfi: NewOpc = W65816::LDA_StackRel; break;
  case W65816::STAfi: NewOpc = W65816::STA_StackRel; break;
  case W65816::ADCfi: NewOpc = W65816::ADC_StackRel; NeedsCarryPrefix = true; break;
  case W65816::SBCfi: NewOpc = W65816::SBC_StackRel; NeedsCarryPrefix = true; IsSub = true; break;
  case W65816::ANDfi: NewOpc = W65816::AND_StackRel; break;
  case W65816::ORAfi: NewOpc = W65816::ORA_StackRel; break;
  case W65816::EORfi: NewOpc = W65816::EOR_StackRel; break;
  case W65816::CMPfi: NewOpc = W65816::CMP_StackRel; break;
  default:
    llvm_unreachable("W65816: unhandled instruction in eliminateFrameIndex");
  }

  int FI = MI.getOperand(FIOperandNum).getIndex();
  int FrameOffset = MFI.getObjectOffset(FI);
  int ImmOffset = MI.getOperand(FIOperandNum + 1).getImm();

  // WDC stack-relative addressing: `LDA disp,S` computes effective
  // address S + disp.  Both fixed objects (args) and local objects
  // are stored at addresses relative to entry-SP; my prologue has
  // shifted S down by StackSize.  So:
  //   address = entry_S + FrameOffset
  //   S       = entry_S - StackSize
  //   disp    = address - S
  //           = FrameOffset + StackSize
  int Offset = FrameOffset + ImmOffset + (int)MFI.getStackSize();

  if (Offset < 0 || Offset > 0xFF) {
    report_fatal_error("W65816: frame offset out of stack-relative range");
  }

  // Emit the carry-prep instruction first if the operation needs it.
  if (NeedsCarryPrefix) {
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
            TII.get(IsSub ? W65816::SEC : W65816::CLC));
  }
  BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(NewOpc))
      .addImm(Offset);
  MI.eraseFromParent();
  return true;
}

Register W65816RegisterInfo::getFrameRegister(const MachineFunction &MF) const {
  return W65816::SP;
}
