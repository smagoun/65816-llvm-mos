//===-- W65816CounterFold.cpp - End loops on a counter they keep anyway --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// IR-level, after loop strength reduction (and UnLSR): a loop that has one
// counter for its accesses and another only to know when to stop
//
//   lda table,x ; ... ; inx ; inx ; lda n,s ; dec a ; sta n,s ; bne loop
//
// ends on the first one instead, compared with the value it has after the
// last turn, and the second goes:
//
//   lda table,x ; ... ; inx ; inx ; cpx #end ; bne loop
//
// Only the low 16 bits are compared, also of a pointer or an i32 counter.
// They tell the turns apart as long as |step| * turns < 2^16: until the last
// turn the counter is a nonzero distance below 2^16 away from its end.  The
// most turns there can be come from the types, the conditions the loop is
// entered under, and the size of a global array the loop walks along: with
// `long a[300]`, `a[i]` in every turn, there are at most 300.
//
// The generic -lsr-term-fold compares the whole counter: two compares for
// i32 and pointers, more than the counter it removes costs.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/IVDescriptors.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Operator.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Transforms/Utils/ScalarEvolutionExpander.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-counter-fold"


namespace {


// The span the low 16 bits can tell apart.
constexpr uint64_t MaxSpan = 0xFFFF;

// What the end value may cost to compute, once, ahead of the loop.
constexpr unsigned EndBudget = 2;

// How many values to look at behind a counter's start.
constexpr unsigned MaxBehindStart = 16;


class W65816CounterFold : public FunctionPass {
public:
  static char ID;
  W65816CounterFold() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 end loops on a counter they keep anyway";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<AssumptionCacheTracker>();
    AU.addRequired<DominatorTreeWrapperPass>();
    AU.addRequired<LoopInfoWrapperPass>();
    AU.addRequired<ScalarEvolutionWrapperPass>();
    AU.addRequired<TargetTransformInfoWrapperPass>();
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override;

private:
  ScalarEvolution *SE = nullptr;
  const TargetTransformInfo *TTI = nullptr;
  AssumptionCache *AC = nullptr;
  DominatorTree *DT = nullptr;

  uint64_t turnsByAccess(Loop *L);
  PHINode *findKept(Loop *L, PHINode *Counter, uint64_t Turns, int64_t &Step);
  Value *pinStart(PHINode *Kept, BasicBlock *Pre);
  bool fold(Loop *L);
};


} // namespace


char W65816CounterFold::ID = 0;

INITIALIZE_PASS_BEGIN(W65816CounterFold, DEBUG_TYPE,
                      "W65816 end loops on a kept counter", false, false)
INITIALIZE_PASS_DEPENDENCY(AssumptionCacheTracker)
INITIALIZE_PASS_DEPENDENCY(DominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ScalarEvolutionWrapperPass)
INITIALIZE_PASS_DEPENDENCY(TargetTransformInfoWrapperPass)
INITIALIZE_PASS_END(W65816CounterFold, DEBUG_TYPE,
                    "W65816 end loops on a kept counter", false, false)


// How often L can go around before an access it makes in every turn has left
// the global it is to: MaxSpan + 1 if no access tells.  The accesses are those
// with the 16-bit offsets that W65816ShortIndex gives them.
uint64_t W65816CounterFold::turnsByAccess(Loop *L) {
  uint64_t Turns = MaxSpan + 1;
  for (BasicBlock *BB : L->blocks()) {
    if (!DT->dominates(BB, L->getLoopLatch()))
      continue;
    for (Instruction &I : *BB) {
      const Value *Ptr = getLoadStorePointerOperand(&I);
      if (!Ptr)
        continue;
      auto *GEP = dyn_cast<GEPOperator>(Ptr);
      if (GEP && GEP->hasAllConstantIndices())
        GEP = dyn_cast<GEPOperator>(GEP->getPointerOperand());
      if (!GEP || GEP->getNumIndices() != 1 ||
          !GEP->getSourceElementType()->isIntegerTy(8))
        continue;
      auto *GV = dyn_cast<GlobalVariable>(GEP->getPointerOperand());
      auto *Ext = dyn_cast<CastInst>(GEP->getOperand(1));
      if (!GV || !GV->getValueType()->isSized() || !Ext ||
          !(isa<ZExtInst>(Ext) || isa<SExtInst>(Ext)) ||
          !Ext->getOperand(0)->getType()->isIntegerTy(16))
        continue;
      uint64_t Size = I.getDataLayout().getTypeAllocSize(GV->getValueType());
      auto *AR = dyn_cast<SCEVAddRecExpr>(SE->getSCEV(Ext->getOperand(0)));
      if (!AR || AR->getLoop() != L || !AR->isAffine())
        continue;
      auto *C = dyn_cast<SCEVConstant>(AR->getStepRecurrence(*SE));
      if (!C || C->isZero())
        continue;
      // The first offset past either end is outside the global in 16 bits too.
      uint64_t Step = C->getAPInt().abs().getZExtValue();
      if (Size == 0 || Size + Step > MaxSpan)
        continue;
      Turns = std::min(Turns, divideCeil(Size, Step));
    }
  }
  return Turns;
}


// Another counter of L, used by more than its own step, whose low 16 bits
// differ in each of Turns turns.  An integer rather than a pointer: its end
// is more often a constant.
PHINode *W65816CounterFold::findKept(Loop *L, PHINode *Counter, uint64_t Turns,
                                     int64_t &Step) {
  PHINode *Best = nullptr;
  for (PHINode &P : L->getHeader()->phis()) {
    if (&P == Counter || !SE->isSCEVable(P.getType()))
      continue;
    bool IsPtr = P.getType()->isPointerTy();
    if (!IsPtr && P.getType()->getIntegerBitWidth() < 16)
      continue;
    auto *AR = dyn_cast<SCEVAddRecExpr>(SE->getSCEV(&P));
    if (!AR || AR->getLoop() != L || !AR->isAffine())
      continue;
    auto *C = dyn_cast<SCEVConstant>(AR->getStepRecurrence(*SE));
    if (!C || C->getAPInt().getSignificantBits() > 17)
      continue;
    int64_t S = C->getAPInt().getSExtValue();
    if (S == 0 || uint64_t(std::abs(S)) * Turns > MaxSpan)
      continue;
    auto *Next = dyn_cast<Instruction>(
        P.getIncomingValueForBlock(L->getLoopLatch()));
    if (!Next || !is_contained(Next->operands(), &P) ||
        !(Next->getOpcode() == Instruction::Add ||
          isa<GetElementPtrInst>(Next)))
      continue;
    // One that only steps is on its way out too: nothing gained.
    if (all_of(P.users(), [&](User *U) { return U == Next; }) &&
        all_of(Next->users(), [&](User *U) { return U == &P; }))
      continue;
    if (!Best || (Best->getType()->isPointerTy() && !IsPtr)) {
      Best = &P;
      Step = S;
    }
  }
  return Best;
}


// Kept's start, made a value that is the same at each use: neither undef nor
// poison, which the new compare would branch on.  Most starts could be poison
// only for the flags on the arithmetic behind them (`gep inbounds`): those
// go.  A freeze does for the rest, but it hides `global + n` from selection.
Value *W65816CounterFold::pinStart(PHINode *Kept, BasicBlock *Pre) {
  Value *From = Kept->getIncomingValueForBlock(Pre);
  Instruction *At = Pre->getTerminator();
  SmallPtrSet<Value *, 8> Seen;
  SmallVector<Value *, 8> Work{From};
  SmallVector<Instruction *, 8> Flagged;
  while (!Work.empty()) {
    Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second || isGuaranteedNotToBeUndefOrPoison(V, AC, At, DT))
      continue;
    auto *Op = dyn_cast<Operator>(V);
    if (!Op || Seen.size() > MaxBehindStart ||
        canCreateUndefOrPoison(Op, /*ConsiderFlagsAndMetadata=*/false)) {
      From = IRBuilder<>(At).CreateFreeze(From);
      Kept->setIncomingValueForBlock(Pre, From);
      return From;
    }
    if (auto *I = dyn_cast<Instruction>(V))
      Flagged.push_back(I);
    append_range(Work, Op->operands());
  }
  for (Instruction *I : Flagged) {
    I->dropPoisonGeneratingAnnotations();
    SE->forgetValue(I);
  }
  // An address constant is what it is, `inbounds` or not.
  return From;
}


bool W65816CounterFold::fold(Loop *L) {
  BasicBlock *Pre = L->getLoopPreheader(), *Latch = L->getLoopLatch();
  if (!Pre || !Latch)
    return false;
  auto *Br = dyn_cast<CondBrInst>(Latch->getTerminator());
  auto *Cmp = Br ? dyn_cast<ICmpInst>(Br->getCondition()) : nullptr;
  if (!Cmp || !Cmp->hasOneUse() || !L->isLoopInvariant(Cmp->getOperand(1)))
    return false;

  // A counter for that compare alone.
  auto *Next = dyn_cast<BinaryOperator>(Cmp->getOperand(0));
  PHINode *Counter;
  Value *Start, *By;
  if (!Next || !matchSimpleRecurrence(Next, Counter, Start, By) ||
      Counter->getParent() != L->getHeader() ||
      !all_of(Counter->users(), [&](User *U) { return U == Next; }) ||
      !all_of(Next->users(),
              [&](User *U) { return U == Counter || U == Cmp; }))
    return false;

  // Times the latch goes back before this compare ends the loop.
  const SCEV *Back = SE->getExitCount(L, Latch);
  if (isa<SCEVCouldNotCompute>(Back))
    return false;
  uint64_t Turns = SE->getUnsignedRangeMax(SE->applyLoopGuards(Back, L))
                       .getLimitedValue(MaxSpan + 1) + 1;
  Turns = std::min(Turns, turnsByAccess(L));
  if (Turns > MaxSpan)
    return false;
  int64_t Step = 0;
  PHINode *Kept = findKept(L, Counter, Turns, Step);
  if (!Kept)
    return false;

  // The end value, ahead of the loop.
  Type *I16 = Type::getInt16Ty(Br->getContext());
  Instruction *At = Pre->getTerminator();
  IRBuilder<> PB(At);
  Value *N;
  if (auto *C = dyn_cast<SCEVConstant>(Back)) {
    N = PB.getInt16(C->getAPInt().getZExtValue() + 1);
  } else {
    SCEVExpander X(*SE, "counterend");
    const SCEV *Low = SE->getTruncateOrZeroExtend(Back, I16);
    if (!X.isSafeToExpand(Low) ||
        X.isHighCostExpansion(Low, L, EndBudget, TTI, At))
      return false;
    N = PB.CreateAdd(X.expandCodeFor(Low, I16, At), PB.getInt16(1));
  }
  auto low16 = [&](IRBuilder<> &B, Value *V) {
    if (V->getType()->isPointerTy())
      V = B.CreatePtrToInt(V, B.getInt32Ty());
    return B.CreateTrunc(V, I16);
  };
  Value *End = PB.CreateAdd(
      low16(PB, pinStart(Kept, Pre)), PB.CreateMul(N, ConstantInt::getSigned(I16, Step)));

  // The last step now counts; it may wrap where nothing read it before.
  auto *KeptNext = cast<Instruction>(Kept->getIncomingValueForBlock(Latch));
  KeptNext->dropPoisonGeneratingFlags();
  IRBuilder<> LB(Br);
  bool TrueGoesBack = Br->getSuccessor(0) == L->getHeader();
  Br->setCondition(
      LB.CreateICmp(TrueGoesBack ? ICmpInst::ICMP_NE : ICmpInst::ICMP_EQ,
                    low16(LB, KeptNext), End));
  SE->forgetLoop(L);
  Cmp->eraseFromParent();
  Counter->replaceAllUsesWith(PoisonValue::get(Counter->getType()));
  Counter->eraseFromParent();
  Next->eraseFromParent();
  return true;
}


bool W65816CounterFold::runOnFunction(Function &F) {
  if (skipFunction(F))
    return false;
  LoopInfo &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
  SE = &getAnalysis<ScalarEvolutionWrapperPass>().getSE();
  TTI = &getAnalysis<TargetTransformInfoWrapperPass>().getTTI(F);
  AC = &getAnalysis<AssumptionCacheTracker>().getAssumptionCache(F);
  DT = &getAnalysis<DominatorTreeWrapperPass>().getDomTree();

  bool Changed = false;
  for (Loop *L : LI.getLoopsInPreorder())
    Changed |= fold(L);
  return Changed;
}


FunctionPass *llvm::createW65816CounterFold() {
  return new W65816CounterFold();
}
