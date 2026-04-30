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

// Maps IMGn to its DP address ($D0..$DE in steps of 2).  Returns -1 if
// the reg isn't an IMG.
static int imgDPAddr(Register R) {
  switch (R) {
  case W65816::IMG0: return 0xD0;
  case W65816::IMG1: return 0xD2;
  case W65816::IMG2: return 0xD4;
  case W65816::IMG3: return 0xD6;
  case W65816::IMG4: return 0xD8;
  case W65816::IMG5: return 0xDA;
  case W65816::IMG6: return 0xDC;
  case W65816::IMG7: return 0xDE;
  default: return -1;
  }
}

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
  // A → IMGn / IMGn → A: STA dp / LDA dp.  IMGn is DP-backed at fixed
  // addresses $D0..$DE — see imgDPAddr above.
  int srcImg = imgDPAddr(SrcReg);
  int dstImg = imgDPAddr(DestReg);
  if (DestReg == W65816::A && srcImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDA_DP)).addImm(srcImg);
    return;
  }
  if (dstImg >= 0 && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::STA_DP)).addImm(dstImg);
    return;
  }
  // IMGn → IMGm: route through A.  Caller is responsible for ensuring
  // A is dead at this program point (regalloc usually arranges this).
  if (srcImg >= 0 && dstImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDA_DP)).addImm(srcImg);
    BuildMI(MBB, I, DL, get(W65816::STA_DP)).addImm(dstImg);
    return;
  }
  // X → IMGn / IMGn → X: STX dp / LDX dp.  Avoids the A-bridge that
  // TAX/TXA would impose; critical for i32-first-arg signatures
  // (live-in $a + $x) where bridging X via A clobbers $a's value
  // before it can be saved.  Caught by udivmod and iterative qsort.
  if (dstImg >= 0 && SrcReg == W65816::X) {
    BuildMI(MBB, I, DL, get(W65816::STX_DP)).addImm(dstImg);
    return;
  }
  if (DestReg == W65816::X && srcImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDX_DP)).addImm(srcImg);
    return;
  }
  // Y → IMGn / IMGn → Y: STY dp / LDY dp — symmetric.
  if (dstImg >= 0 && SrcReg == W65816::Y) {
    BuildMI(MBB, I, DL, get(W65816::STY_DP)).addImm(dstImg);
    return;
  }
  if (DestReg == W65816::Y && srcImg >= 0) {
    BuildMI(MBB, I, DL, get(W65816::LDY_DP)).addImm(srcImg);
    return;
  }
  // DPF0 → A: emit `LDA $F0`.  DPF0 is the pseudo-physreg carrier
  // for an i64-returning call's high 16 bits; LowerCall builds a
  // CopyFromReg(DPF0) glued to the call so the SDAG combiner /
  // scheduler can't merge or reorder reads across calls.
  if (DestReg == W65816::A && SrcReg == W65816::DPF0) {
    BuildMI(MBB, I, DL, get(W65816::LDA_DP)).addImm(0xF0);
    return;
  }
  // A → DPF0: emit `STA $F0`.  Used by LowerReturn for the i64 high
  // half; using a true direct-page store is critical because plain
  // ISD::STORE with addr=0xF0 was lowering to `(d,s),y` indirect via
  // DBR — which silently broke under DBR != 0 (e.g. after a bank
  // switch).  STA dp uses D + dp directly, ignoring DBR.
  if (DestReg == W65816::DPF0 && SrcReg == W65816::A) {
    BuildMI(MBB, I, DL, get(W65816::STA_DP)).addImm(0xF0);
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
  // and zero offset.  When regalloc hands us a spill from X or Y, bridge
  // through A (TXA / TYA) — same rationale as loadRegFromStackSlot.
  DebugLoc DL = MI != MBB.end() ? MI->getDebugLoc() : DebugLoc();
  if (SrcReg == W65816::X || SrcReg == W65816::Y) {
    unsigned XferOp = (SrcReg == W65816::X) ? W65816::TXA : W65816::TYA;
    BuildMI(MBB, MI, DL, get(XferOp));
    SrcReg = W65816::A;
  }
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
  // LDAfi only knows how to put the value in A.  If regalloc asks for
  // a spill into X or Y, we have to bridge through A: LDA d,S then
  // TAX / TAY.  Without this, the MIR has `$x = LDAfi` but the asm
  // printer emits just `LDA d,S` (which writes A, not X) — a silent
  // miscompile that surfaced as i64 subtract chains using stale X
  // values for the second word (caught by udivmod's `a - q*b` mod
  // computation).
  DebugLoc DL = MI != MBB.end() ? MI->getDebugLoc() : DebugLoc();
  if (DestReg == W65816::A) {
    BuildMI(MBB, MI, DL, get(W65816::LDAfi), DestReg)
        .addFrameIndex(FrameIdx)
        .addImm(0);
    return;
  }
  if (DestReg == W65816::X || DestReg == W65816::Y) {
    // Load via A, then transfer.  A is implicitly clobbered.
    BuildMI(MBB, MI, DL, get(W65816::LDAfi), W65816::A)
        .addFrameIndex(FrameIdx)
        .addImm(0);
    unsigned XferOp = (DestReg == W65816::X) ? W65816::TAX : W65816::TAY;
    BuildMI(MBB, MI, DL, get(XferOp));
    return;
  }
  // Fallback: assume A path (covers Acc16 / Wide16 vregs by class).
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

int W65816InstrInfo::getSPAdjust(const MachineInstr &MI) const {
  unsigned Opc = MI.getOpcode();
  // ADJCALLSTACKDOWN returns 0 (we don't pre-shift SP — PUSH16 does
  // it incrementally).  ADJCALLSTACKUP returns -N where N is the
  // first immediate (= total pushed bytes); this counterbalances
  // the +2 contributions accumulated from each PUSH16 so SPAdj
  // returns to 0 at the end of the call sequence.
  if (Opc == W65816::ADJCALLSTACKDOWN)
    return 0;
  if (Opc == W65816::ADJCALLSTACKUP) {
    // The immediate is the byte count.
    if (MI.getNumOperands() > 0 && MI.getOperand(0).isImm())
      return -static_cast<int>(MI.getOperand(0).getImm());
    return 0;
  }
  if (Opc == W65816::PUSH16 || Opc == W65816::PUSH16X)
    return 2;
  return TargetInstrInfo::getSPAdjust(MI);
}

unsigned W65816InstrInfo::getInstSizeInBytes(const MachineInstr &MI) const {
  // Meta-instructions emit nothing — PHI nodes get eliminated, COPY
  // gets lowered to TXA/TYA/TAY/TAX or LDA/STA, KILL/IMPLICIT_DEF/
  // BUNDLE/CFI_INSTRUCTION/DBG_VALUE leave no bytes.  For COPY we
  // could be more precise (1 or 2 bytes depending on transfer) but
  // returning 0 is fine: the size estimate just needs to be a lower
  // bound for the BranchExpand pass's distance estimate.
  if (MI.isMetaInstruction()) return 0;

  unsigned Opc = MI.getOpcode();

  // ADJCALLSTACKDOWN / ADJCALLSTACKUP get expanded to PLA loops or
  // TSC/CLC/ADC/TCS bracket; estimate ~8 bytes worst case.
  if (Opc == W65816::ADJCALLSTACKDOWN || Opc == W65816::ADJCALLSTACKUP)
    return 8;

  // Pseudo expansions handled by AsmPrinter that emit multiple
  // bytes need explicit estimates; a missing case underestimates
  // and risks branch-range errors.  Rough byte counts below mirror
  // each pseudo's expansion in W65816AsmPrinter::emitInstruction.
  switch (Opc) {
  // i8 immediate ops wrap with SEP/REP: SEP(2) + op(2) + REP(2) = 6.
  case W65816::LDAi8imm:
  case W65816::ADCi8imm:
  case W65816::SBCi8imm:
  case W65816::ANDi8imm:
  case W65816::ORAi8imm:
  case W65816::EORi8imm:
  case W65816::CMPi8imm:
    return 6 + (Opc == W65816::ADCi8imm || Opc == W65816::SBCi8imm ? 1 : 0);
  // i8 abs load wraps: SEP(2) + LDA_Abs(3) + REP(2) = 7.
  case W65816::LDA8abs:
    return 7;
  // i8 abs store wraps: SEP(2) + STA_Abs(3) + REP(2) = 7.
  case W65816::STA8abs:
    return 7;
  // STA8fi: SEP(2) + STA d,S(2) + REP(2) = 6 (PEI expansion).
  case W65816::STA8fi:
    return 6;
  // i16 ADC/SBC pseudos prepend CLC/SEC: 1 + 3 = 4 bytes.
  case W65816::ADCi16imm:
  case W65816::SBCi16imm:
  case W65816::ADCabs:
  case W65816::SBCabs:
    return 4;
  // ADDframe: TSC + CLC + ADC #imm = 1 + 1 + 3 = 5.
  case W65816::ADDframe:
    return 5;
  // ALLOCAfi: STA dp + TSC + SEC + SBC dp + TCS + INC A = 2+1+1+2+1+1 = 8.
  case W65816::ALLOCAfi:
    return 8;
  // PUSH16 / PUSH16X: PHA / PHX = 1 byte.
  case W65816::PUSH16:
  case W65816::PUSH16X:
    return 1;
  // JSLpseudo: jsl is 4 bytes.
  case W65816::JSLpseudo:
    return 4;
  default:
    break;
  }

  // Real (non-pseudo) instruction: tablegen-defined Size.
  unsigned Size = MI.getDesc().getSize();
  if (Size != 0) return Size;

  // Fallback for any pseudo we forgot to enumerate: 4 bytes is a
  // pessimistic-but-safe upper bound on most W65816 instructions.
  return 4;
}
