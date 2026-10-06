//===-- W65816SplitLoopExits.cpp - Split critical loop-exit edges --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// IR-level, the last pass before ISel: give each critical edge out of a
// loop into a block with PHIs a block of its own.
//
// PHI elimination puts a PHI's copy at the end of the predecessor the
// value comes from.  When that predecessor is a loop block that also
// branches back into the loop, the copy runs on every trip, not just the
// one that leaves: a search loop's `return p` copies p (four instructions
// for a far pointer) and its `return NULL` a zero into the return value's
// home each time round (CoreMark's core_list_find spent a quarter of its
// trip on them).  LLVM splits such edges in PHI elimination itself, but
// only through MachineBasicBlock::SplitCriticalEdge, which needs
// analyzeBranch to understand the predecessor's conditional branch, and
// W65816InstrInfo keeps conditional branches opaque on purpose (see
// analyzeBranch).  Split here instead: the copy moves into the new block,
// which runs once per exit and ends in a branch to the old target.
// CodeGenPrepare, which would merge the new block back, has already run.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/Analysis/CFG.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-split-loop-exits"


namespace {


class W65816SplitLoopExits : public FunctionPass {
public:
  static char ID;
  W65816SplitLoopExits() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 split critical loop-exit edges";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<LoopInfoWrapperPass>();
    AU.addRequired<DominatorTreeWrapperPass>();
  }

  bool runOnFunction(Function &F) override;
};


} // namespace


char W65816SplitLoopExits::ID = 0;

INITIALIZE_PASS_BEGIN(W65816SplitLoopExits, DEBUG_TYPE,
                      "W65816 split critical loop-exit edges", false, false)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(DominatorTreeWrapperPass)
INITIALIZE_PASS_END(W65816SplitLoopExits, DEBUG_TYPE,
                    "W65816 split critical loop-exit edges", false, false)


// Whether V is what a header PHI of L takes over a back edge: the loop
// keeps it in that PHI's register already, so a copy of it on the way out
// coalesces into that register wherever PHI elimination puts it, and the
// split only moves the allocator's choices around (sumOfSquares' running
// total gained a store a trip from it).
static bool isCarriedValue(Value *V, Loop *L) {
  for (PHINode &P : L->getHeader()->phis())
    for (unsigned K = 0, E = P.getNumIncomingValues(); K != E; ++K)
      if (P.getIncomingValue(K) == V && L->contains(P.getIncomingBlock(K)))
        return true;
  return false;
}


bool W65816SplitLoopExits::runOnFunction(Function &F) {
  if (skipFunction(F) || getenv("W65816_DISABLE_SPLIT_LOOP_EXITS"))
    return false;
  LoopInfo &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
  DominatorTree &DT = getAnalysis<DominatorTreeWrapperPass>().getDomTree();
  // Collect first: splitting adds blocks and edges.
  SmallVector<std::pair<Instruction *, unsigned>, 8> Edges;
  for (BasicBlock &BB : F) {
    Loop *L = LI.getLoopFor(&BB);
    Instruction *TI = BB.getTerminator();
    if (!L || !TI || TI->getNumSuccessors() < 2 ||
        !(isa<CondBrInst>(TI) || isa<SwitchInst>(TI)))
      continue;
    for (unsigned I = 0, E = TI->getNumSuccessors(); I != E; ++I) {
      BasicBlock *Succ = TI->getSuccessor(I);
      if (L->contains(Succ) || !isa<PHINode>(Succ->begin()) ||
          Succ->getSinglePredecessor() || Succ->isEHPad())
        continue;
      // Worth it only for a copy that would really run each trip: of a
      // constant, or of a value the loop does not carry.
      bool Worth = false;
      for (PHINode &P : Succ->phis())
        if (!isCarriedValue(P.getIncomingValueForBlock(&BB), L))
          Worth = true;
      if (Worth)
        Edges.push_back({TI, I});
    }
  }
  bool Changed = false;
  CriticalEdgeSplittingOptions Opts(&DT, &LI);
  Opts.setMergeIdenticalEdges();
  for (auto [TI, I] : Edges)
    if (isCriticalEdge(TI, I) && SplitCriticalEdge(TI, I, Opts))
      Changed = true;
  return Changed;
}


FunctionPass *llvm::createW65816SplitLoopExits() {
  return new W65816SplitLoopExits();
}
