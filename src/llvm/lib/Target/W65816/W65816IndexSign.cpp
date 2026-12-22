//===-- W65816IndexSign.cpp - Global-array indexes known to be 16 bits ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// IR-level, before ISel: `@global[X]`, with X an i32 known to be below 2^16,
// becomes `@global[zext (trunc X to i16)]`.
//
// `lda global,x` adds X unsigned, so selection uses it only for an index it
// can see is not negative; any other pays `clc ; adc #global` first
// (globalIndexOperands in W65816ISelLowering.cpp).  Selection sees one block
// at a time.  It does not see that an index computed in another block was
// zero-extended there, nor the range of the i32 counter that loop strength
// reduction makes of a loop's index, casts and all.  The zero-extension next
// to the access tells it; both the trunc and the zext are free.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/KnownBits.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-index-sign"


namespace {


class W65816IndexSign : public FunctionPass {
public:
  static char ID;
  W65816IndexSign() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 zero-extend global-array indexes known to be 16 bits";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<AssumptionCacheTracker>();
    AU.addRequired<DominatorTreeWrapperPass>();
    AU.addRequired<ScalarEvolutionWrapperPass>();
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override;
};


} // namespace


char W65816IndexSign::ID = 0;

INITIALIZE_PASS_BEGIN(W65816IndexSign, DEBUG_TYPE,
                      "W65816 zero-extend global-array indexes", false, false)
INITIALIZE_PASS_DEPENDENCY(AssumptionCacheTracker)
INITIALIZE_PASS_DEPENDENCY(DominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ScalarEvolutionWrapperPass)
INITIALIZE_PASS_END(W65816IndexSign, DEBUG_TYPE,
                    "W65816 zero-extend global-array indexes", false, false)


bool W65816IndexSign::runOnFunction(Function &F) {
  if (skipFunction(F))
    return false;
  DominatorTree &DT = getAnalysis<DominatorTreeWrapperPass>().getDomTree();
  ScalarEvolution &SE = getAnalysis<ScalarEvolutionWrapperPass>().getSE();
  AssumptionCache &AC =
      getAnalysis<AssumptionCacheTracker>().getAssumptionCache(F);
  const DataLayout &DL = F.getDataLayout();

  auto is16Bits = [&](Value *V, Instruction *At) {
    return computeKnownBits(V, SimplifyQuery(DL, &DT, &AC, At))
                   .countMaxActiveBits() <= 16 ||
           SE.getUnsignedRangeMax(SE.getSCEV(V)).getActiveBits() <= 16;
  };

  SmallVector<std::pair<GetElementPtrInst *, unsigned>, 16> Work;
  for (Instruction &I : instructions(F)) {
    auto *GEP = dyn_cast<GetElementPtrInst>(&I);
    if (!GEP || !isa<GlobalVariable>(GEP->getPointerOperand()))
      continue;
    for (unsigned K = 1, E = GEP->getNumOperands(); K != E; ++K) {
      Value *X = GEP->getOperand(K);
      if (isa<Constant>(X) || !X->getType()->isIntegerTy(32))
        continue;
      // One selection already sees.
      auto *Ext = dyn_cast<ZExtInst>(X);
      if (Ext && Ext->getParent() == GEP->getParent())
        continue;
      if (is16Bits(X, GEP))
        Work.push_back({GEP, K});
    }
  }

  // All are decided before the first change, which SE does not hear of.
  for (auto [GEP, K] : Work) {
    IRBuilder<> B(GEP);
    Value *Lo = B.CreateTrunc(GEP->getOperand(K), B.getInt16Ty());
    GEP->setOperand(K, B.CreateZExt(Lo, B.getInt32Ty()));
  }
  return !Work.empty();
}


FunctionPass *llvm::createW65816IndexSign() { return new W65816IndexSign(); }
