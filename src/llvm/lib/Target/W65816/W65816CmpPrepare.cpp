//===-- W65816CmpPrepare.cpp - Shape compares before ISel ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// IR-level compare shaping.  Runs in addISelPrepare, after LSR and
// CodeGenPrepare, so no later IR pass reshapes what it produces.
//
// 1. Loop tests on the incremented counter.  For a constant bound,
//    instcombine turns `++i < N` into `i < N-1`; LSR's post-increment
//    rewrite gets only as far as `(i+1) - 1 < N-1`, which SelectionDAG folds
//    straight back to `i < N-1`.  Either way the old and the new counter are
//    both live at the test, which for an i32 counter is a second register
//    pair, an add into it and the copies back (~27 cycles a trip in a byte
//    loop).  Rewriting `V pred C` as `(V+1) pred (C+1)`, with V+1 already
//    computed in the block, leaves one counter live and lets
//    W65816I32IncFold increment it in place.  Valid when neither V+1 nor C+1
//    wraps in the predicate's signedness (ScalarEvolution's range of V rules
//    out V == MAX); == and != hold either way.
//
// 2. i32 == / != feeding a branch.  lowerI32Cmp answers them without a
//    branch as (lo ^ rlo) | (hi ^ rhi), which costs a temporary and ~24-27
//    cycles against another variable (a pointer end, say) or a constant
//    whose halves are both non-zero.  Splitting the compare into two i16
//    compares joined by `or` (!=) or `and` (==) lets SelectionDAGBuilder
//    emit one branch per half.  The low halves go first: values that differ
//    mostly differ there, so one compare usually decides.  Against zero, or
//    a constant with a zero half, the XOR form is a single `lda ; eor ; ora`
//    and stays.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Transforms/Utils/Local.h"

using namespace llvm;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "w65816-cmp-prepare"


namespace {


class W65816CmpPrepare : public FunctionPass {
public:
  static char ID;
  W65816CmpPrepare() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 compare shaping before ISel";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<ScalarEvolutionWrapperPass>();
  }

  bool runOnFunction(Function &F) override;
};


} // namespace


char W65816CmpPrepare::ID = 0;

INITIALIZE_PASS_BEGIN(W65816CmpPrepare, DEBUG_TYPE,
                      "W65816 compare shaping before ISel", false, false)
INITIALIZE_PASS_DEPENDENCY(ScalarEvolutionWrapperPass)
INITIALIZE_PASS_END(W65816CmpPrepare, DEBUG_TYPE,
                    "W65816 compare shaping before ISel", false, false)


// The value V + 1, if the block already computes it before Cmp: either V is
// `(X + 1) - 1` (LSR's post-increment form) or a user of V is `add V, 1`.
// W must be the increment itself: for V = `i - 1` in a count-down loop, i is
// the OLD counter, and moving the test onto it is the very problem this
// fixes, in reverse.
static Value *findIncremented(Value *V, ICmpInst *Cmp) {
  Value *W;
  if (match(V, m_Add(m_Value(W), m_AllOnes())) &&
      match(W, m_Add(m_Value(), m_One())))
    return W;
  for (User *U : V->users()) {
    auto *Inc = dyn_cast<Instruction>(U);
    if (!Inc || Inc->getParent() != Cmp->getParent() ||
        !Inc->comesBefore(Cmp))
      continue;
    if (match(Inc, m_Add(m_Specific(V), m_One())))
      return Inc;
  }
  return nullptr;
}


// Transform 1: `V pred C` -> `(V+1) pred (C+1)`.  V may be left dead; it is
// queued on MaybeDead rather than deleted here, because deleting it could
// take another compare still on the caller's worklist with it.
static bool compareIncremented(ICmpInst *Cmp, ScalarEvolution &SE,
                               SmallVectorImpl<WeakTrackingVH> &MaybeDead) {
  auto *C = dyn_cast<ConstantInt>(Cmp->getOperand(1));
  Value *V = Cmp->getOperand(0);
  // A constant V (not folded yet) has users all over the module.
  if (!C || isa<Constant>(V) || !V->getType()->isIntegerTy())
    return false;
  Value *W = findIncremented(V, Cmp);
  if (!W)
    return false;
  const APInt &K = C->getValue();
  if (!Cmp->isEquality()) {
    bool Signed = Cmp->isSigned();
    if (Signed ? K.isMaxSignedValue() : K.isMaxValue())
      return false;
    if (!SE.isSCEVable(V->getType()))
      return false;
    // V's range alone settles a counter with a constant start; one with a
    // variable start needs the induction proof isKnownPredicate does (below
    // the maximum on loop entry, and after every step the back edge takes).
    const SCEV *S = SE.getSCEV(V);
    unsigned Bits = K.getBitWidth();
    APInt Max = Signed ? APInt::getSignedMaxValue(Bits)
                       : APInt::getMaxValue(Bits);
    ConstantRange R = Signed ? SE.getSignedRange(S) : SE.getUnsignedRange(S);
    if (R.contains(Max) &&
        !SE.isKnownPredicate(Signed ? ICmpInst::ICMP_SLT : ICmpInst::ICMP_ULT,
                             S, SE.getConstant(Max)))
      return false;
  }
  Cmp->setOperand(0, W);
  Cmp->setOperand(1, ConstantInt::get(C->getType(), K + 1));
  // samesign was a fact about V and C, not about V+1 and C+1.
  Cmp->setSameSign(false);
  MaybeDead.push_back(V);
  return true;
}


// True if one half of the i32 constant is zero, where the XOR form of an
// equality test is already as cheap as a branch pair.
static bool hasZeroHalf(const ConstantInt *C) {
  uint64_t K = C->getZExtValue();
  return (K & 0xFFFFu) == 0 || (K >> 16) == 0;
}


// Transform 2: split an i32 (or pointer) == / != that only feeds its block's
// conditional branch into per-half i16 compares.
static bool splitEquality32(ICmpInst *Cmp, const DataLayout &DL) {
  if (!Cmp->isEquality() || !Cmp->hasOneUse())
    return false;
  auto *Br = dyn_cast<CondBrInst>(Cmp->user_back());
  if (!Br || Br->getParent() != Cmp->getParent())
    return false;
  Type *Ty = Cmp->getOperand(0)->getType();
  if (Ty->isPointerTy() ? DL.getPointerTypeSizeInBits(Ty) != 32
                        : !Ty->isIntegerTy(32))
    return false;
  Value *L = Cmp->getOperand(0);
  Value *R = Cmp->getOperand(1);
  if (auto *RC = dyn_cast<Constant>(R)) {
    if (RC->isNullValue())
      return false;
    if (auto *RI = dyn_cast<ConstantInt>(RC); RI && hasZeroHalf(RI))
      return false;
  }
  IRBuilder<> B(Cmp);
  Type *I16 = B.getInt16Ty();
  Type *I32 = B.getInt32Ty();
  if (Ty->isPointerTy()) {
    L = B.CreatePtrToInt(L, I32);
    R = B.CreatePtrToInt(R, I32);
  }
  ICmpInst::Predicate P = Cmp->getPredicate();
  Value *Lo = B.CreateICmp(P, B.CreateTrunc(L, I16), B.CreateTrunc(R, I16));
  Value *Hi = B.CreateICmp(P, B.CreateTrunc(B.CreateLShr(L, 16), I16),
                           B.CreateTrunc(B.CreateLShr(R, 16), I16));
  Value *Both = P == ICmpInst::ICMP_NE ? B.CreateOr(Lo, Hi)
                                       : B.CreateAnd(Lo, Hi);
  Cmp->replaceAllUsesWith(Both);
  Cmp->eraseFromParent();
  return true;
}


bool W65816CmpPrepare::runOnFunction(Function &F) {
  if (skipFunction(F))
    return false;
  ScalarEvolution &SE = getAnalysis<ScalarEvolutionWrapperPass>().getSE();
  const DataLayout &DL = F.getDataLayout();

  SmallVector<ICmpInst *, 16> Cmps;
  for (Instruction &I : instructions(F))
    if (auto *Cmp = dyn_cast<ICmpInst>(&I))
      Cmps.push_back(Cmp);

  bool Changed = false;
  SmallVector<WeakTrackingVH, 8> MaybeDead;
  for (ICmpInst *Cmp : Cmps) {
    // The increment rewrite first: it can turn a loop's `!=` test onto the
    // new counter, which the split then handles like any other.
    Changed |= compareIncremented(Cmp, SE, MaybeDead);
    Changed |= splitEquality32(Cmp, DL);
  }
  RecursivelyDeleteTriviallyDeadInstructionsPermissive(MaybeDead);
  return Changed;
}


FunctionPass *llvm::createW65816CmpPrepare() {
  return new W65816CmpPrepare();
}
