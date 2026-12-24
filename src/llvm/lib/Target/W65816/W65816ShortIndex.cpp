//===-- W65816ShortIndex.cpp - 16-bit array offsets for LSR --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// IR-level, around loop strength reduction.  `flags[k]`, k an int, reads
// `lda flags,x`: a 16-bit offset is all it needs.  To LSR the address is a
// 32-bit value, though, and so is every part of it: the 16-bit counter k,
// which the loop keeps for its test, is no use to it, and it makes a far
// pointer that steps next to k, with a 32-bit step if the step varies.
//
// So, before LSR, the address of an access to a global of less than 64 KB
// becomes
//
//   getelementptr i8, @flags, (zext (hidden offset16))  [+ K]
//
// with the offset worked out in 16 bits, and `hidden` an llvm.expect, which
// scalar evolution does not look through: what LSR sees, and reduces, is a
// use of a 16-bit value.  After LSR the second instance of the pass takes the
// llvm.expects out again.
//
// Accesses at related offsets share one, see runOnFunction.
//
// 16 bits are enough because an access lies inside the global.  A program may
// still read just before an array on purpose (`a[-1]`), so an offset not
// known to be positive is sign-extended, which keeps those addresses right.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Transforms/Utils/Local.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-short-index"


namespace {


// How far before a global an access may be and still get its offset right.
constexpr int64_t MaxBefore = 256;

// How far to shift an offset for an array with larger elements: `asl`s.
constexpr unsigned MaxShift = 2;


class W65816ShortIndex : public FunctionPass {
public:
  static char ID;
  W65816ShortIndex(bool Reveal = false) : FunctionPass(ID), Reveal(Reveal) {}

  StringRef getPassName() const override {
    return Reveal ? "W65816 reveal 16-bit array offsets"
                  : "W65816 16-bit array offsets for LSR";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    if (!Reveal) {
      AU.addRequired<LoopInfoWrapperPass>();
      AU.addRequired<ScalarEvolutionWrapperPass>();
    }
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override;

private:
  // A load or store at GV + K + sum(Terms), each term an index and its scale.
  struct Access {
    Instruction *I;
    Value *Ptr;
    GlobalVariable *GV;
    uint64_t Size;
    SmallMapVector<Value *, APInt, 4> Terms;
    int64_t K;
    const SCEV *Var;    // sum(Terms), 32 bits
    const SCEV *Total;  // K + Var
    int64_t Step;       // of Total in its loop, 0 if not a constant
  };
  // An offset already hidden in a block, by its value.
  using HiddenMap = DenseMap<std::pair<BasicBlock *, const SCEV *>, Value *>;

  bool reveal(Function &F);
  bool describe(Instruction &I, Loop *L, Access &A);
  bool related(const Access &A, const SCEV *Base, unsigned Shift, int64_t &K);
  Value *hidden(const Access &A, const SCEV *Off, int64_t K, unsigned Shift);
  bool shareOffset(const Access &A, ArrayRef<const SCEV *> Bases);
  bool ownOffset(const Access &A);
  void setAddress(const Access &A, Value *Offset, bool Positive, int64_t K);

  ScalarEvolution *SE = nullptr;
  const DataLayout *DL = nullptr;
  HiddenMap Hidden;
  bool Reveal;
};


} // namespace


char W65816ShortIndex::ID = 0;

INITIALIZE_PASS_BEGIN(W65816ShortIndex, DEBUG_TYPE,
                      "W65816 16-bit array offsets for LSR", false, false)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ScalarEvolutionWrapperPass)
INITIALIZE_PASS_END(W65816ShortIndex, DEBUG_TYPE,
                    "W65816 16-bit array offsets for LSR", false, false)

FunctionPass *llvm::createW65816ShortIndex(bool Reveal) {
  return new W65816ShortIndex(Reveal);
}


bool W65816ShortIndex::reveal(Function &F) {
  bool Changed = false;
  for (Instruction &I : make_early_inc_range(instructions(F))) {
    auto *II = dyn_cast<IntrinsicInst>(&I);
    if (!II || II->getIntrinsicID() != Intrinsic::expect)
      continue;
    II->replaceAllUsesWith(II->getArgOperand(0));
    II->eraseFromParent();
    Changed = true;
  }
  return Changed;
}


// Take apart the address of I, a load or store in L: true if it is a global
// plus something a loop counts.
bool W65816ShortIndex::describe(Instruction &I, Loop *L, Access &A) {
  A.I = &I;
  A.Ptr = getLoadStorePointerOperand(&I);
  if (!A.Ptr || A.Ptr->getType()->getPointerAddressSpace() != 0)
    return false;
  APInt K(32, 0);
  Value *Base = A.Ptr;
  while (auto *GEP = dyn_cast<GEPOperator>(Base)) {
    if (GEP->getType()->isVectorTy() ||
        !GEP->collectOffset(*DL, 32, A.Terms, K))
      return false;
    Base = GEP->getPointerOperand();
  }
  A.GV = dyn_cast<GlobalVariable>(Base);
  if (!A.GV || A.Terms.empty() || A.GV->isThreadLocal() ||
      !A.GV->getValueType()->isSized())
    return false;
  A.Size = DL->getTypeAllocSize(A.GV->getValueType());
  if (A.Size == 0 || A.Size > 0xFFFF)
    return false;
  A.K = K.getSExtValue();

  Type *I32 = Type::getInt32Ty(I.getContext());
  A.Var = SE->getZero(I32);
  for (auto &[V, Scale] : A.Terms) {
    if (V->getType()->getIntegerBitWidth() > 32)
      return false;
    A.Var = SE->getAddExpr(
        A.Var, SE->getMulExpr(SE->getNoopOrSignExtend(SE->getSCEV(V), I32),
                              SE->getConstant(Scale)));
  }
  A.Total = SE->getAddExpr(A.Var, SE->getConstant(K));
  if (!SCEVExprContains(A.Total,
                        [](const SCEV *S) { return isa<SCEVAddRecExpr>(S); }))
    return false;
  A.Step = 0;
  if (auto *AR = dyn_cast<SCEVAddRecExpr>(A.Total);
      AR && AR->getLoop() == L && AR->isAffine())
    if (auto *C = dyn_cast<SCEVConstant>(AR->getStepRecurrence(*SE)))
      A.Step = C->getAPInt().getSExtValue();
  return true;
}


// Is A's offset (Base << Shift) + K for some constant K?
bool W65816ShortIndex::related(const Access &A, const SCEV *Base,
                               unsigned Shift, int64_t &K) {
  auto *D = dyn_cast<SCEVConstant>(SE->getMinusSCEV(
      A.Total, SE->getMulExpr(Base, SE->getConstant(Base->getType(),
                                                    uint64_t(1) << Shift))));
  if (!D)
    return false;
  K = D->getAPInt().getSExtValue();
  return true;
}


// (K + sum(A.Terms)) >> Shift in 16 bits, which is Off, hidden; null if the
// shift does not come out even.
Value *W65816ShortIndex::hidden(const Access &A, const SCEV *Off, int64_t K,
                                unsigned Shift) {
  Value *&H = Hidden[{A.I->getParent(), Off}];
  if (H)
    return H;
  uint64_t Mask = (uint64_t(1) << Shift) - 1;
  if ((K & Mask) || any_of(A.Terms, [&](auto &T) {
        return (T.second.getZExtValue() & Mask) != 0;
      }))
    return nullptr;
  IRBuilder<> B(A.I);
  Type *I16 = B.getInt16Ty();
  Value *Sum = nullptr;
  for (auto &[V, Scale] : A.Terms) {
    APInt S16 = Scale.ashr(Shift).trunc(16);
    if (S16.isZero())
      continue;
    // Any extension of a 16-bit value is that value again.
    Value *Term = V;
    if (isa<ZExtInst>(V) || isa<SExtInst>(V))
      if (Value *Narrow = cast<CastInst>(V)->getOperand(0);
          Narrow->getType() == I16)
        Term = Narrow;
    Term = B.CreateSExtOrTrunc(Term, I16);
    if (S16.isPowerOf2())
      Term = S16.isOne() ? Term : B.CreateShl(Term, S16.logBase2());
    else
      Term = B.CreateMul(Term, ConstantInt::get(I16, S16));
    Sum = Sum ? B.CreateAdd(Sum, Term) : Term;
  }
  K >>= Shift;
  if (!Sum)
    Sum = B.getInt16(uint16_t(K));
  else if (K)
    Sum = B.CreateAdd(Sum, B.getInt16(uint16_t(K)));
  H = B.CreateIntrinsic(Intrinsic::expect, {I16}, {Sum, B.getInt16(0)},
                        nullptr, "short");
  return H;
}


void W65816ShortIndex::setAddress(const Access &A, Value *Offset,
                                  bool Positive, int64_t K) {
  IRBuilder<> B(A.I);
  Type *I32 = B.getInt32Ty();
  Value *Wide = Positive ? B.CreateZExt(Offset, I32) : B.CreateSExt(Offset, I32);
  Value *Addr = B.CreateGEP(B.getInt8Ty(), A.GV, Wide);
  if (K)
    Addr = B.CreateGEP(B.getInt8Ty(), Addr, ConstantInt::getSigned(I32, K));
  A.I->setOperand(isa<LoadInst>(A.I) ? LoadInst::getPointerOperandIndex()
                                     : StoreInst::getPointerOperandIndex(),
                  Addr);
}


// One of Bases, offsets known not to be negative, that serves A too.
bool W65816ShortIndex::shareOffset(const Access &A,
                                   ArrayRef<const SCEV *> Bases) {
  for (const SCEV *Base : Bases) {
    for (unsigned Shift = 0; Shift <= MaxShift; ++Shift) {
      int64_t K;
      if (!related(A, Base, Shift, K) || K < 0 || K >= int64_t(A.Size))
        continue;
      Value *H = hidden(A, Base, A.K - K, Shift);
      if (!H)
        continue;
      if (Shift)
        H = IRBuilder<>(A.I).CreateShl(H, Shift);
      setAddress(A, H, /*Positive=*/true, K);
      return true;
    }
  }
  return false;
}


// An offset for A alone.
bool W65816ShortIndex::ownOffset(const Access &A) {
  bool Positive = SE->isKnownNonNegative(A.Var) && A.K >= 0;
  bool KeepK;
  if (Positive) {
    KeepK = uint64_t(A.K) < A.Size;
  } else {
    if (A.Size > uint64_t(0x7FFF - 2 * MaxBefore))
      return false;
    KeepK = A.K >= -MaxBefore && A.K < int64_t(A.Size);
  }
  setAddress(A,
             hidden(A, KeepK ? A.Var : A.Total, KeepK ? 0 : A.K, /*Shift=*/0),
             Positive, KeepK ? A.K : 0);
  return true;
}


bool W65816ShortIndex::runOnFunction(Function &F) {
  if (Reveal)
    return reveal(F);
  static const bool Disabled = getenv("W65816_DISABLE_SHORT_INDEX");
  if (Disabled || skipFunction(F))
    return false;
  LoopInfo &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
  SE = &getAnalysis<ScalarEvolutionWrapperPass>().getSE();
  DL = &F.getDataLayout();
  Hidden.clear();
  SmallVector<WeakTrackingVH, 16> Old;
  for (Loop *L : LI.getLoopsInPreorder()) {
    SmallVector<Access, 8> Accesses;
    for (BasicBlock *BB : L->blocks()) {
      if (LI.getLoopFor(BB) != L)
        continue;
      for (Instruction &I : *BB) {
        Access A;
        if ((isa<LoadInst>(I) || isa<StoreInst>(I)) && describe(I, L, A))
          Accesses.push_back(std::move(A));
      }
    }

    // Offsets that differ by a constant share the least one, the difference
    // going into the operand (`lda b+4,x`), and so do offsets of elements two
    // or four times the size: `asl` costs less than a counter.
    SmallVector<const Access *, 8> ByStep;
    for (const Access &A : Accesses)
      ByStep.push_back(&A);
    stable_sort(ByStep, [](const Access *A, const Access *B) {
      return uint64_t(std::abs(A->Step)) - 1 < uint64_t(std::abs(B->Step)) - 1;
    });
    SmallVector<const SCEV *, 4> Bases;
    for (const Access *A : ByStep) {
      bool Found = false;
      for (const SCEV *&Base : Bases) {
        for (unsigned Shift = 0; Shift <= MaxShift && !Found; ++Shift) {
          int64_t K;
          if (!related(*A, Base, Shift, K) || (K < 0 && Shift))
            continue;
          if (K < 0 && SE->isKnownNonNegative(A->Total))
            Base = A->Total;
          Found = true;
        }
        if (Found)
          break;
      }
      if (!Found && SE->isKnownNonNegative(A->Total))
        Bases.push_back(A->Total);
    }

    for (const Access &A : Accesses)
      if (shareOffset(A, Bases) || ownOffset(A))
        Old.push_back(A.Ptr);
  }
  RecursivelyDeleteTriviallyDeadInstructionsPermissive(Old);
  return !Hidden.empty();
}
