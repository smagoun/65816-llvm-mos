//===-- W65816CommuteReload.cpp - Fold a reload into a commutative op ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// Pre-emit peephole, last: A is stored, something else is loaded, and the
// stored word is the other operand of a commutative op:
//
//     sta  3,s              sta  3,s
//     lda  0xd0     =>      ora  0xd0
//     ora  3,s
//
// After the store A equals the slot, so the op can take the loaded operand
// instead and the load goes (4 or 5 cycles, 2 or 3 bytes).  The op reads
// memory at the same point the load did, so even an operand that overlaps
// the slot reads the same bytes, and N / Z come out the same.  ORA, AND,
// EOR and ADC (a CLC may sit between the load and an ADC; LDA leaves C
// alone either way).  The two allocator-assigned operands of a far
// pointer's null test (`stx dp ; sta d,s ; lda dp ; ora d,s`) are the
// common case.  The slot is a stack or direct-page word only, never an
// absolute address that could be an I/O register reading back something
// else.
//
// Kill switch: W65816_DISABLE_COMMUTE_RELOAD=1.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-commute-reload"

namespace {

class W65816CommuteReload : public MachineFunctionPass {
public:
  static char ID;
  W65816CommuteReload() : MachineFunctionPass(ID) {}
  bool runOnMachineFunction(MachineFunction &MF) override;
  StringRef getPassName() const override {
    return "W65816 fold a reload into a commutative op";
  }
};

char W65816CommuteReload::ID = 0;

// One addressing mode of LDA and the same mode of ORA / AND / EOR / ADC.
struct ModeRow {
  unsigned Lda;
  unsigned Ora;
  unsigned And;
  unsigned Eor;
  unsigned Adc;
};

const ModeRow Modes[] = {
    {W65816::LDA_Abs, W65816::ORA_Abs, W65816::AND_Abs, W65816::EOR_Abs,
     W65816::ADC_Abs},
    {W65816::LDA_AbsX, W65816::ORA_AbsX, W65816::AND_AbsX, W65816::EOR_AbsX,
     W65816::ADC_AbsX},
    {W65816::LDA_AbsY, W65816::ORA_AbsY, W65816::AND_AbsY, W65816::EOR_AbsY,
     W65816::ADC_AbsY},
    {W65816::LDA_DP, W65816::ORA_DP, W65816::AND_DP, W65816::EOR_DP,
     W65816::ADC_DP},
    {W65816::LDA_DPInd, W65816::ORA_DPInd, W65816::AND_DPInd,
     W65816::EOR_DPInd, W65816::ADC_DPInd},
    {W65816::LDA_DPIndLong, W65816::ORA_DPIndLong, W65816::AND_DPIndLong,
     W65816::EOR_DPIndLong, W65816::ADC_DPIndLong},
    {W65816::LDA_DPIndLongY, W65816::ORA_DPIndLongY, W65816::AND_DPIndLongY,
     W65816::EOR_DPIndLongY, W65816::ADC_DPIndLongY},
    {W65816::LDA_DPIndX, W65816::ORA_DPIndX, W65816::AND_DPIndX,
     W65816::EOR_DPIndX, W65816::ADC_DPIndX},
    {W65816::LDA_DPIndY, W65816::ORA_DPIndY, W65816::AND_DPIndY,
     W65816::EOR_DPIndY, W65816::ADC_DPIndY},
    {W65816::LDA_DPX, W65816::ORA_DPX, W65816::AND_DPX, W65816::EOR_DPX,
     W65816::ADC_DPX},
    {W65816::LDA_Imm16, W65816::ORA_Imm16, W65816::AND_Imm16,
     W65816::EOR_Imm16, W65816::ADC_Imm16},
    {W65816::LDA_Imm8, W65816::ORA_Imm8, W65816::AND_Imm8, W65816::EOR_Imm8,
     W65816::ADC_Imm8},
    {W65816::LDA_Long, W65816::ORA_Long, W65816::AND_Long, W65816::EOR_Long,
     W65816::ADC_Long},
    {W65816::LDA_LongX, W65816::ORA_LongX, W65816::AND_LongX,
     W65816::EOR_LongX, W65816::ADC_LongX},
    {W65816::LDA_StackRel, W65816::ORA_StackRel, W65816::AND_StackRel,
     W65816::EOR_StackRel, W65816::ADC_StackRel},
    {W65816::LDA_StackRelIndY, W65816::ORA_StackRelIndY,
     W65816::AND_StackRelIndY, W65816::EOR_StackRelIndY,
     W65816::ADC_StackRelIndY},
};

const ModeRow *rowOfLoad(unsigned Opc) {
  for (const ModeRow &R : Modes)
    if (R.Lda == Opc)
      return &R;
  return nullptr;
}

// The op of Row with the kind of Opc (an ORA / AND / EOR / ADC in Ref's
// mode), or 0.
unsigned sameKind(unsigned Opc, const ModeRow &Ref, const ModeRow &Row) {
  if (Opc == Ref.Ora)
    return Row.Ora;
  if (Opc == Ref.And)
    return Row.And;
  if (Opc == Ref.Eor)
    return Row.Eor;
  if (Opc == Ref.Adc)
    return Row.Adc;
  return 0;
}

} // namespace

bool W65816CommuteReload::runOnMachineFunction(MachineFunction &MF) {
  if (getenv("W65816_DISABLE_COMMUTE_RELOAD"))
    return false;
  const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();
  const ModeRow *DpRow = rowOfLoad(W65816::LDA_DP);
  const ModeRow *SrRow = rowOfLoad(W65816::LDA_StackRel);
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    for (auto It = MBB.begin(); It != MBB.end(); ++It) {
      unsigned StOpc = It->getOpcode();
      if ((StOpc != W65816::STA_DP && StOpc != W65816::STA_StackRel) ||
          !It->getOperand(0).isImm())
        continue;
      const ModeRow *SlotRow = StOpc == W65816::STA_DP ? DpRow : SrRow;
      auto Ld = std::next(It);
      if (Ld == MBB.end())
        continue;
      const ModeRow *LdRow = rowOfLoad(Ld->getOpcode());
      if (!LdRow)
        continue;
      auto Op = std::next(Ld);
      if (Op != MBB.end() && Op->getOpcode() == W65816::CLC)
        ++Op;
      if (Op == MBB.end() || Op->getNumOperands() == 0 ||
          !Op->getOperand(0).isImm() ||
          Op->getOperand(0).getImm() != It->getOperand(0).getImm())
        continue;
      unsigned NewOpc = sameKind(Op->getOpcode(), *SlotRow, *LdRow);
      if (!NewOpc)
        continue;
      MachineInstrBuilder New =
          BuildMI(MBB, Op, Op->getDebugLoc(), TII->get(NewOpc));
      for (const MachineOperand &MO : Ld->explicit_operands())
        New.add(MO);
      Op->eraseFromParent();
      Ld->eraseFromParent();
      Changed = true;
    }
  }
  return Changed;
}

FunctionPass *llvm::createW65816CommuteReload() {
  return new W65816CommuteReload();
}
