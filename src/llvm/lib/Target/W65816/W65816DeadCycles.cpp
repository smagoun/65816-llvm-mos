//===-- W65816DeadCycles.cpp - Delete values only they themselves read ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pre-RA pass, on SSA.  Deletes instructions whose results only feed each
// other around a loop, which no use count shows to be dead:
//
//   %hi = PHI %init, %bb.0, %hinext, %bb.1
//   ...
//   %hinext = ADCEi16imm %hi, 0, implicit-def dead $p, implicit $p
//
// The IR's counters are often i32 (a pointer-sized index, or a strided one
// LoopStrengthReduce made), and the halves come apart only at selection
// (Wide32 ones in W65816LowerWide32).  An index into the data bank reads the
// low half alone, so the high half is stepped, and kept in a stack slot, for
// nothing: 17 cycles and up at each iteration.  MachineDCE needs a value
// without uses, and OptimizePHIs follows only PHIs and copies.
//
// An instruction is live if it does more than define registers, or defines a
// physical register that is read (a carry: the low half's step stays), or if
// a live one reads its result.  The others go.
//
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/Support/Debug.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-dead-cycles"

namespace {

class W65816DeadCycles : public MachineFunctionPass {
public:
  static char ID;
  W65816DeadCycles() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "W65816 dead cycles"; }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }
  bool runOnMachineFunction(MachineFunction &MF) override;
};

} // namespace

char W65816DeadCycles::ID = 0;

INITIALIZE_PASS(W65816DeadCycles, DEBUG_TYPE, "W65816 dead cycles", false,
                false)

FunctionPass *llvm::createW65816DeadCycles() { return new W65816DeadCycles(); }

// Live whatever becomes of the virtual registers it defines.
static bool isRoot(const MachineInstr &MI) {
  if (!MI.wouldBeTriviallyDead())
    return true;
  // Nor one that defines none: the markers around a call, say, whose
  // definition of the stack pointer is marked dead.
  bool DefinesVirtual = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return true;
    if (!MO.isReg() || !MO.isDef())
      continue;
    if (MO.getReg().isVirtual())
      DefinesVirtual = true;
    else if (!MO.isDead())
      return true;
  }
  return !DefinesVirtual;
}

bool W65816DeadCycles::runOnMachineFunction(MachineFunction &MF) {
  if (skipFunction(MF.getFunction()))
    return false;
  MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MRI.isSSA())
    return false;

  DenseSet<const MachineInstr *> Live;
  SmallVector<const MachineInstr *, 64> Work;
  for (MachineBasicBlock &MBB : MF)
    for (MachineInstr &MI : MBB)
      if (!MI.isDebugInstr() && isRoot(MI)) {
        Live.insert(&MI);
        Work.push_back(&MI);
      }
  while (!Work.empty()) {
    const MachineInstr *MI = Work.pop_back_val();
    for (const MachineOperand &MO : MI->operands())
      if (MO.isReg() && MO.getReg().isVirtual())
        for (MachineInstr &Def : MRI.def_instructions(MO.getReg()))
          if (Live.insert(&Def).second)
            Work.push_back(&Def);
  }

  SmallVector<MachineInstr *, 16> Dead;
  for (MachineBasicBlock &MBB : MF)
    for (MachineInstr &MI : MBB)
      if (!MI.isDebugInstr() && !Live.count(&MI))
        Dead.push_back(&MI);
  for (MachineInstr *MI : Dead) {
    LLVM_DEBUG(dbgs() << "dead: " << *MI);
    for (const MachineOperand &MO : MI->operands()) {
      if (!MO.isReg() || !MO.getReg().isVirtual())
        continue;
      if (MO.isDef())
        MRI.markUsesInDebugValueAsUndef(MO.getReg());
      else // Its kill may have been the last use here.
        MRI.clearKillFlags(MO.getReg());
    }
    MI->eraseFromParent();
  }
  return !Dead.empty();
}
