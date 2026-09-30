//===-- W65816CmpSink.cpp - Keep a compare next to its branch --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// PHI elimination puts a loop's back-edge copies before the block's first
// terminator.  Here that is the conditional branch; the compare that sets
// its flags is an ordinary instruction above it, so the copies land between
// the two:
//
//   CMPfi %next, %stack.5            ; p + 1 == end ?
//   %s   = COPY %sum                 ; the loop-carried values
//   %p   = COPY %next
//   BNE %bb.loop
//
// Every copy becomes an LDA / STA / TXA after register allocation, which
// rewrites N and Z, and W65816StackSlotCleanup then has to save the flags
// around them with PHP / PLP: 7 cycles on every trip round a
// `while (p != end)` loop.
//
// Right after the register coalescer, this pass moves the flag-setting
// instruction down to a BEQ / BNE / BMI / BPL, past virtual-register COPYs
// that do not define anything it reads or read anything it defines.  The allocator
// then sees the compare at the end of the block and gives the copies (and
// its own splits, which go before the compare's operands are needed) the
// room above it.  LiveIntervals are updated in place.
//
//===----------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SlotIndexes.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/Debug.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-cmp-sink"

namespace {

class W65816CmpSink : public MachineFunctionPass {
public:
  static char ID;
  W65816CmpSink() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override {
    return "W65816 sink compare to its branch";
  }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<LiveIntervalsWrapperPass>();
    AU.addPreserved<LiveIntervalsWrapperPass>();
    AU.addPreserved<SlotIndexesWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }
  bool runOnMachineFunction(MachineFunction &MF) override;
};

} // namespace

char W65816CmpSink::ID = 0;
char &llvm::W65816CmpSinkID = W65816CmpSink::ID;

INITIALIZE_PASS_BEGIN(W65816CmpSink, DEBUG_TYPE,
                      "W65816 sink compare to its branch", false, false)
INITIALIZE_PASS_DEPENDENCY(LiveIntervalsWrapperPass)
INITIALIZE_PASS_END(W65816CmpSink, DEBUG_TYPE,
                    "W65816 sink compare to its branch", false, false)

// A copy between two virtual registers: no flags, no memory, no physical
// register the compare could care about.
static bool isVirtualCopy(const MachineInstr &MI) {
  return MI.isCopy() && MI.getOperand(0).getReg().isVirtual() &&
         MI.getOperand(1).getReg().isVirtual();
}

// True when moving Test below Copy keeps every value the same: Copy does
// not write a register Test reads or writes, and does not read one Test
// writes.
static bool canPass(const MachineInstr &Test, const MachineInstr &Copy) {
  Register Dst = Copy.getOperand(0).getReg();
  Register Src = Copy.getOperand(1).getReg();
  for (const MachineOperand &MO : Test.operands()) {
    if (!MO.isReg() || !MO.getReg())
      continue;
    if (MO.getReg() == Dst)
      return false;
    if (MO.isDef() && MO.getReg() == Src)
      return false;
  }
  return true;
}

bool W65816CmpSink::runOnMachineFunction(MachineFunction &MF) {
  if (skipFunction(MF.getFunction()))
    return false;
  LiveIntervals &LIS = getAnalysis<LiveIntervalsWrapperPass>().getLIS();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    MachineBasicBlock::iterator Br = MBB.getFirstTerminator();
    if (Br == MBB.end())
      continue;
    // Only a branch on N or Z: the copies' loads and transfers leave C and
    // V alone, so a BCC / BCS / BVC / BVS never needed the wrap, and moving
    // the end of a CMP / SBC carry chain away from its first half only
    // costs the allocator a register (a TAX / TXA round trip).
    unsigned BrOpc = Br->getOpcode();
    if (BrOpc != W65816::BEQ && BrOpc != W65816::BNE &&
        BrOpc != W65816::BMI && BrOpc != W65816::BPL)
      continue;
    // Walk up over the copies to the instruction that sets the flags.
    MachineInstr *Test = nullptr;
    SmallVector<MachineInstr *, 8> Copies;
    for (MachineBasicBlock::iterator It = Br; It != MBB.begin();) {
      MachineInstr &MI = *--It;
      if (MI.isDebugInstr())
        continue;
      if (isVirtualCopy(MI)) {
        Copies.push_back(&MI);
        continue;
      }
      MachineOperand *PDef =
          MI.findRegisterDefOperand(W65816::P, /*TRI=*/nullptr);
      if (PDef && !PDef->isDead())
        Test = &MI;
      break;
    }
    if (!Test || Copies.empty())
      continue;
    // The copies touch neither memory nor physical registers, so only
    // register dependencies can stop the move; a flag setter with an
    // explicit physical register operand (or a call) is left alone.
    if (Test->isCall())
      continue;
    bool PhysReg = false;
    for (const MachineOperand &MO : Test->operands())
      if (MO.isReg() && MO.getReg().isPhysical() &&
          MO.getReg() != W65816::P && !MO.isImplicit())
        PhysReg = true;
    if (PhysReg)
      continue;
    bool Ok = true;
    for (MachineInstr *C : Copies)
      Ok = Ok && canPass(*Test, *C);
    if (!Ok)
      continue;
    MBB.splice(Br, &MBB, Test->getIterator());
    LIS.handleMove(*Test, /*UpdateFlags=*/true);
    // A copy that used to be the last reader of one of the compare's
    // operands no longer is; greedy works from the intervals, so dropping
    // the stale kill flags is enough.
    for (const MachineOperand &MO : Test->operands())
      if (MO.isReg() && MO.isUse() && MO.getReg().isVirtual())
        MRI.clearKillFlags(MO.getReg());
    LLVM_DEBUG(dbgs() << "cmp-sink: " << *Test);
    Changed = true;
  }
  return Changed;
}

FunctionPass *llvm::createW65816CmpSink() { return new W65816CmpSink(); }
