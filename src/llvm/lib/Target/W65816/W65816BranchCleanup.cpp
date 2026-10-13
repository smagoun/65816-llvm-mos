//===-- W65816BranchCleanup.cpp - Pre-emit branch cleanup ------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Tidies the branches block placement leaves at the end of each block:
//
//   1.  `Bxx next ; BRA other`, where next is the following block, becomes
//       `INV_Bxx other` falling through to next (a loop's `beq exit ; bra
//       loop` becomes `bne loop`: 3 cycles a trip instead of 6).
//   2.  `Bxx X ; BRA X` loses the conditional: both edges go to X.
//   3.  A trailing `BRA next` goes: the block falls through.
//
// Branch lengths are not decided here.  Every branch leaves the compiler
// short and W65816AsmBackend relaxes the ones whose final displacement
// does not fit 8 bits (BRA -> BRL, Bxx -> inverted Bxx over a BRL).  This
// pass used to lengthen them itself, from byte-size estimates taken
// before the passes that still move code (stack-slot promotion, far-
// pointer staging, ...), with a 90-byte safety margin; a quarter of its
// long branches could have stayed short (0.8% of the corpus's .text).
//
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-branch-cleanup"

namespace {

class W65816BranchCleanup : public MachineFunctionPass {
public:
  static char ID;
  W65816BranchCleanup() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override {
    return "W65816 pre-emit branch cleanup";
  }
  bool runOnMachineFunction(MachineFunction &MF) override;
};

} // namespace

char W65816BranchCleanup::ID = 0;

INITIALIZE_PASS(W65816BranchCleanup, DEBUG_TYPE,
                "W65816 pre-emit branch cleanup", false, false)

FunctionPass *llvm::createW65816BranchCleanup() {
  return new W65816BranchCleanup();
}


// The MBB a branch's first operand names, or nullptr.
static MachineBasicBlock *branchTarget(const MachineInstr &MI) {
  if (MI.getNumOperands() < 1 || !MI.getOperand(0).isMBB())
    return nullptr;
  return MI.getOperand(0).getMBB();
}


// Step 3: a block's trailing `BRA next` when next is the following block
// in layout: block placement sometimes leaves one.  3 bytes, 3 cycles.
static bool dropBranchToNext(MachineFunction &MF) {
  bool Changed = false;
  for (auto MBBIt = MF.begin(); MBBIt != MF.end(); ++MBBIt) {
    auto NextMBB = std::next(MBBIt);
    if (NextMBB == MF.end())
      continue;
    auto Last = MBBIt->getLastNonDebugInstr();
    if (Last == MBBIt->end() || Last->getOpcode() != W65816::BRA ||
        branchTarget(*Last) != &*NextMBB)
      continue;
    Last->eraseFromParent();
    Changed = true;
  }
  return Changed;
}


// Step 2: `Bxx X ; BRA X` -- both edges go to X, so the conditional is
// dead.  The shape survives upstream cleanup when the SELECT_CC inserter
// or CodeGenPrepare emitted `br i1 %c, label %X, label %X`.
static bool dropDeadConditionals(MachineFunction &MF) {
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    auto T = MBB.getFirstTerminator();
    while (T != MBB.end()) {
      auto Next = std::next(T);
      if (Next == MBB.end())
        break;
      MachineBasicBlock *CondTarget = branchTarget(*T);
      if (W65816Helpers::invertCondOpcode(T->getOpcode()) == 0 ||
          Next->getOpcode() != W65816::BRA || !CondTarget ||
          CondTarget != branchTarget(*Next)) {
        ++T;
        continue;
      }
      T = T->eraseFromParent();
      Changed = true;
    }
  }
  return Changed;
}


// Step 1: `Bxx next ; BRA other`, next the following block, becomes
// `INV_Bxx other`, falling through to next.  The common case is a tight
// loop's `beq exit ; bra loop` with the exit placed after the body: the
// back edge becomes one `bne loop` (3 cycles a trip, not 6).
static bool invertCondToFallThrough(MachineFunction &MF,
                                    const TargetInstrInfo *TII) {
  bool Changed = false;
  for (auto MBBIt = MF.begin(); MBBIt != MF.end(); ++MBBIt) {
    auto NextMBB = std::next(MBBIt);
    if (NextMBB == MF.end())
      continue;
    auto T = MBBIt->getFirstTerminator();
    if (T == MBBIt->end())
      continue;
    unsigned InvOpc = W65816Helpers::invertCondOpcode(T->getOpcode());
    auto N = std::next(T);
    if (InvOpc == 0 || N == MBBIt->end() || N->getOpcode() != W65816::BRA)
      continue;
    MachineBasicBlock *CondTarget = branchTarget(*T);
    MachineBasicBlock *UncondTarget = branchTarget(*N);
    if (!UncondTarget || CondTarget != &*NextMBB ||
        CondTarget == UncondTarget)
      continue;
    T->setDesc(TII->get(InvOpc));
    T->getOperand(0).setMBB(UncondTarget);
    N->eraseFromParent();
    Changed = true;
  }
  return Changed;
}


bool W65816BranchCleanup::runOnMachineFunction(MachineFunction &MF) {
  const TargetInstrInfo *TII = MF.getSubtarget<W65816Subtarget>().getInstrInfo();
  bool Changed = invertCondToFallThrough(MF, TII);
  Changed |= dropDeadConditionals(MF);
  Changed |= dropBranchToNext(MF);
  return Changed;
}
