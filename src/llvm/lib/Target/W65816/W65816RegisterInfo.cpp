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
  case W65816::LDAfi: {
    // LDAfi targets A.  If the regalloc parked the dest in X or Y
    // (which can happen via Idx16 vreg coalescing), bridge through A
    // by appending a TAX / TAY.
    Register Dst = MI.getOperand(0).getReg();
    int FI = MI.getOperand(FIOperandNum).getIndex();
    int FrameOffset = MFI.getObjectOffset(FI);
    int ImmOffset = MI.getOperand(FIOperandNum + 1).getImm();
    int Offset = FrameOffset + ImmOffset + (int)MFI.getStackSize() + SPAdj;
    if (FrameOffset < 0) Offset += 1;
    if (Offset < 0 || Offset > 0xFF)
      report_fatal_error("W65816: frame offset out of stack-relative range");
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
            TII.get(W65816::LDA_StackRel))
        .addImm(Offset)
        .addReg(W65816::A, RegState::ImplicitDefine);
    if (Dst == W65816::X) {
      BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::TAX));
    } else if (Dst == W65816::Y) {
      BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::TAY));
    }
    MI.eraseFromParent();
    return true;
  }
  case W65816::STAfi: {
    // Wide16-source STAfi: if the source ended up in IMGn (DP-backed),
    // prepend LDA dp so the value reaches A before the actual store.
    int FI = MI.getOperand(FIOperandNum).getIndex();
    int FrameOffset = MFI.getObjectOffset(FI);
    int ImmOffset = MI.getOperand(FIOperandNum + 1).getImm();
    // +1 skew for locals: the 65816 SP points to next-FREE byte (empty
    // descending), but LLVM PEI assigns FrameOffset assuming SP points
    // to the first-USED byte (full descending).  Without the +1, slot 0
    // ends up at S+0 — exactly where the next JSL writes its return
    // address bank.  Args have positive FrameOffset (caller pushed them
    // at S+1..S+N already, the JSL push naturally puts them at S+4+N
    // in callee), so they don't need the skew.
    int Offset = FrameOffset + ImmOffset + (int)MFI.getStackSize() + SPAdj;
    if (FrameOffset < 0) Offset += 1;
    if (Offset < 0 || Offset > 0xFF)
      report_fatal_error("W65816: frame offset out of stack-relative range");
    Register Src = MI.getOperand(0).getReg();
    int srcDP = -1;
    switch (Src) {
    case W65816::IMG0:  srcDP = 0xD0; break;
    case W65816::IMG1:  srcDP = 0xD2; break;
    case W65816::IMG2:  srcDP = 0xD4; break;
    case W65816::IMG3:  srcDP = 0xD6; break;
    case W65816::IMG4:  srcDP = 0xD8; break;
    case W65816::IMG5:  srcDP = 0xDA; break;
    case W65816::IMG6:  srcDP = 0xDC; break;
    case W65816::IMG7:  srcDP = 0xDE; break;
    case W65816::IMG8:  srcDP = 0xC0; break;
    case W65816::IMG9:  srcDP = 0xC2; break;
    case W65816::IMG10: srcDP = 0xC4; break;
    case W65816::IMG11: srcDP = 0xC6; break;
    case W65816::IMG12: srcDP = 0xC8; break;
    case W65816::IMG13: srcDP = 0xCA; break;
    case W65816::IMG14: srcDP = 0xCC; break;
    case W65816::IMG15: srcDP = 0xCE; break;
    default: break;
    }
    if (srcDP >= 0) {
      BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
              TII.get(W65816::LDA_DP)).addImm(srcDP);
    }
    // Note: STAfi with X or Y source is NOT supported here — adding a
    // TXA/TYA pre-bracket would clobber A which a downstream STAfi $a
    // may still need (the prologue stashes arg0_lo from A and arg0_ml
    // from X via two adjacent STAfi, and putting A's STA *before* X's
    // is the caller's responsibility).  storeRegToStackSlot already
    // bridges X/Y → A for spills it generates.
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
            TII.get(W65816::STA_StackRel))
        .addImm(Offset)
        .addReg(W65816::A, RegState::Implicit);
    MI.eraseFromParent();
    return true;
  }
  case W65816::ADCfi: NewOpc = W65816::ADC_StackRel; NeedsCarryPrefix = true; break;
  case W65816::SBCfi: NewOpc = W65816::SBC_StackRel; NeedsCarryPrefix = true; IsSub = true; break;
  // ADCEfi / SBCEfi are the chained-carry variants used as the hi half of a
  // multi-precision split.  No CLC/SEC prefix — they read the carry left
  // in P by the previous addc/adde/subc/sube.
  case W65816::ADCEfi: NewOpc = W65816::ADC_StackRel; break;
  case W65816::SBCEfi: NewOpc = W65816::SBC_StackRel; break;
  case W65816::ANDfi: NewOpc = W65816::AND_StackRel; break;
  case W65816::ORAfi: NewOpc = W65816::ORA_StackRel; break;
  case W65816::EORfi: NewOpc = W65816::EOR_StackRel; break;
  case W65816::CMPfi: NewOpc = W65816::CMP_StackRel; break;
  case W65816::LDAfi_indY: NewOpc = W65816::LDA_StackRelIndY; break;
  case W65816::STAfi_indY: NewOpc = W65816::STA_StackRelIndY; break;
  case W65816::STA8fi: {
    // i8 truncating store via stack-rel.  Wrap the store in
    // SEP #$20 / STA d,S / REP #$20 so only one byte is written.  We
    // assume entry M=0 (16-bit accumulator) per the function prologue;
    // restoring REP #$20 after the STA preserves that invariant.
    int FI = MI.getOperand(FIOperandNum).getIndex();
    int FrameOffset = MFI.getObjectOffset(FI);
    int ImmOffset = MI.getOperand(FIOperandNum + 1).getImm();
    int Offset = FrameOffset + ImmOffset + (int)MFI.getStackSize() + SPAdj;
    if (FrameOffset < 0) Offset += 1;  // empty-descending SP skew (see STAfi)
    if (Offset < 0 || Offset > 0xFF)
      report_fatal_error("W65816: frame offset out of stack-relative range");
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::SEP))
        .addImm(0x20)
        .addReg(W65816::P, RegState::ImplicitDefine);
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
            TII.get(W65816::STA_StackRel))
        .addImm(Offset)
        .addReg(W65816::A, RegState::Implicit);
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::REP))
        .addImm(0x20)
        .addReg(W65816::P, RegState::ImplicitDefine);
    MI.eraseFromParent();
    return true;
  }
  case W65816::ADDframe: {
    // LEA-equivalent: emit "TSC; CLC; ADC #disp" so A holds SP + disp,
    // i.e. the address of the stack slot.  TSC has no carry side-effect
    // (it just transfers SP into A), so the CLC + ADC is needed for a
    // clean unsigned add.  Disp uses the same FrameOffset+ImmOffset+
    // StackSize formula as the load/store cases.
    int FI = MI.getOperand(FIOperandNum).getIndex();
    int FrameOffset = MFI.getObjectOffset(FI);
    int ImmOffset = MI.getOperand(FIOperandNum + 1).getImm();
    int Disp = FrameOffset + ImmOffset + (int)MFI.getStackSize() + SPAdj;
    if (FrameOffset < 0) Disp += 1;  // empty-descending SP skew (see STAfi)
    if (Disp < 0 || Disp > 0xFFFF)
      report_fatal_error("W65816: frame offset out of i16 LEA range");
    // TSC: A = SP (implicit def of A, use of SP).
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::TSC))
        .addReg(W65816::A, RegState::ImplicitDefine)
        .addReg(W65816::SP, RegState::Implicit);
    // CLC: clears C.  Models as P-def, P-use (preserves N/V/Z).
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::CLC))
        .addReg(W65816::P, RegState::ImplicitDefine);
    // ADC #imm: reads A and P, writes A and P.
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(), TII.get(W65816::ADC_Imm16))
        .addImm(Disp)
        .addReg(W65816::A, RegState::Implicit)
        .addReg(W65816::A, RegState::ImplicitDefine)
        .addReg(W65816::P, RegState::Implicit)
        .addReg(W65816::P, RegState::ImplicitDefine);
    MI.eraseFromParent();
    return true;
  }
  default:
    llvm_unreachable("W65816: unhandled instruction in eliminateFrameIndex");
  }

  int FI = MI.getOperand(FIOperandNum).getIndex();
  int FrameOffset = MFI.getObjectOffset(FI);
  int ImmOffset = MI.getOperand(FIOperandNum + 1).getImm();

  // WDC stack-relative addressing: `LDA disp,S` computes effective
  // address S + disp.  Both fixed objects (args) and local objects
  // are stored at addresses relative to entry-SP; my prologue has
  // shifted S down by StackSize.  Plus, between ADJCALLSTACKDOWN and
  // ADJCALLSTACKUP, PUSH16/PHA shifts SP further by SPAdj.  So:
  //   address = entry_S + FrameOffset
  //   S       = entry_S - StackSize - SPAdj
  //   disp    = address - S
  //           = FrameOffset + StackSize + SPAdj
  // PLUS a +1 skew for locals: the 65816 SP is empty-descending (points
  // to next-FREE byte), but LLVM PEI assigns FrameOffset assuming SP is
  // full-descending (points to first-USED byte).  Without +1, slot 0
  // ends up at S+0 — clobbered by the next JSL retaddr push.  Args have
  // positive FrameOffset and don't need the skew.
  int Offset = FrameOffset + ImmOffset + (int)MFI.getStackSize() + SPAdj;
  if (FrameOffset < 0) Offset += 1;

  if (Offset < 0 || Offset > 0xFF) {
    report_fatal_error("W65816: frame offset out of stack-relative range");
  }

  // (Prologue-PHA fold reverted — it was correct in isolation but
  // surfaced a separate compile-time hazard via the DAG combiner on
  // shift-by-1 i8.  Saved 1 op per affected function but at the cost
  // of huge compile slowdowns.  Re-enable once the DAG combiner
  // interaction is understood.)

  // Emit the carry-prep instruction first if the operation needs it.
  if (NeedsCarryPrefix) {
    BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
            TII.get(IsSub ? W65816::SEC : W65816::CLC));
  }
  // The MC instructions (LDA_StackRel, STA_StackRel, ADC_StackRel,
  // ADC_Imm16, etc.) don't have explicit Defs/Uses on the accumulator
  // because that's an implicit hardware semantic of every 65816
  // arithmetic/load/store.  Without an explicit Def/Use, post-RA
  // passes (Machine Copy Propagation in particular) miss that an ADC
  // d,S between a TXA and a TAX redefines $a, and elide the TAX as
  // "redundant" — corrupting the return value.  Add the implicit
  // operands here so dataflow tracking is correct.  Match the
  // original pseudo's read/write semantics: LDA defs A only; STA uses
  // A only; ADC/SBC/AND/ORA/EOR/CMP read A and write A (CMP only
  // sets flags, but it still uses A — modelling it as Use is
  // sufficient since it doesn't change A).
  auto Builder = BuildMI(*MI.getParent(), II, MI.getDebugLoc(),
                         TII.get(NewOpc)).addImm(Offset);
  switch (NewOpc) {
  case W65816::LDA_StackRel:
    Builder.addReg(W65816::A, RegState::ImplicitDefine);
    break;
  case W65816::LDA_StackRelIndY:
    // Indirect-Y: A def + Y use.  The Y use is critical — without it,
    // post-RA passes can reorder a Y-defining op past us, leaving the
    // load reading at (ptr + stale_Y).  Caught when modelling the dep
    // for the (sr,s),Y bank-wrap workaround in W65816NegYIndY.
    Builder.addReg(W65816::A, RegState::ImplicitDefine)
           .addReg(W65816::Y, RegState::Implicit);
    break;
  case W65816::STA_StackRel:
    Builder.addReg(W65816::A, RegState::Implicit);
    break;
  case W65816::STA_StackRelIndY:
    // Indirect-Y store: A use + Y use (same Y reasoning as above).
    Builder.addReg(W65816::A, RegState::Implicit)
           .addReg(W65816::Y, RegState::Implicit);
    break;
  case W65816::ADC_StackRel:
  case W65816::SBC_StackRel:
    Builder.addReg(W65816::A, RegState::Implicit)
           .addReg(W65816::A, RegState::ImplicitDefine)
           .addReg(W65816::P, RegState::Implicit)
           .addReg(W65816::P, RegState::ImplicitDefine);
    break;
  case W65816::AND_StackRel:
  case W65816::ORA_StackRel:
  case W65816::EOR_StackRel:
    Builder.addReg(W65816::A, RegState::Implicit)
           .addReg(W65816::A, RegState::ImplicitDefine);
    break;
  case W65816::CMP_StackRel:
    Builder.addReg(W65816::A, RegState::Implicit)
           .addReg(W65816::P, RegState::ImplicitDefine);
    break;
  default:
    break;
  }
  MI.eraseFromParent();
  return true;
}

Register W65816RegisterInfo::getFrameRegister(const MachineFunction &MF) const {
  return W65816::SP;
}
