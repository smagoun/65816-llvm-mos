//===-- W65816CarryPointer.cpp - Pointers that travel with an index -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// IR pass, before loop strength reduction.  In
//
//   do {
//     while (v[i] < p) i++;
//     ...
//     if (i <= j) { ...; i++; }
//   } while (i <= j);
//
// strength reduction walks a pointer in the inner loop, but the outer loop's
// `i` is no arithmetic progression, so it starts that pointer afresh each
// time: sign-extend i, scale it, add it to the 32-bit v.  That costs about
// as much as two turns of the inner loop, and the address is the one the
// last inner loop ended with, give or take a constant.
//
// So where an i16 index goes round nested loops through nothing but PHIs and
// constant steps, let &v[i] go round with it: a pointer PHI beside each index
// PHI, a constant GEP beside each step.  v must be defined before all of it.
//
//   * A step counts only if it cannot wrap in the index's own signedness
//     (nsw under a sext, nuw under a zext); then &v[i + c] == &v[i] + c.
//   * Any other value that enters the web is a root: its address is worked
//     out before it comes in, outside the loops that do not change it.  None may come in inside the loop this
//     is meant to clear of address arithmetic.
//   * Global and local arrays are left to W65816ShortIndex and to indexed
//     addressing.
//
// Kill switch: W65816_DISABLE_CARRY_POINTER=1.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"

using namespace llvm;
using namespace PatternMatch;

#define DEBUG_TYPE "w65816-carry-pointer"

namespace {

// &Base[ext(Index)], elements of Size bytes.
struct Access {
  GetElementPtrInst *GEP;
  Value *Index;
};

struct Key {
  WeakTrackingVH Base;  // may be an access of another group, rewritten first
  uint64_t Size;
  bool Signed;
  bool operator==(const Key &O) const {
    return Base == O.Base && Size == O.Size && Signed == O.Signed;
  }
};

class W65816CarryPointer : public FunctionPass {
public:
  static char ID;
  W65816CarryPointer() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 carry pointers along with loop indexes";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<LoopInfoWrapperPass>();
    AU.addRequired<DominatorTreeWrapperPass>();
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override;

private:
  // More PHIs than this and the pointer copies cost more than they save.
  static constexpr unsigned MaxPHIs = 12;

  bool collect(PHINode *From, const Key &K, const DominatorTree &DT,
               SmallSetVector<PHINode *, 8> &PHIs) const;
  bool worthIt(ArrayRef<Access> Uses, const SmallSetVector<PHINode *, 8> &PHIs,
               bool Signed, const LoopInfo &LI) const;
};

} // namespace

char W65816CarryPointer::ID = 0;

INITIALIZE_PASS_BEGIN(W65816CarryPointer, DEBUG_TYPE,
                      "W65816 carry pointers with indexes", false, false)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(DominatorTreeWrapperPass)
INITIALIZE_PASS_END(W65816CarryPointer, DEBUG_TYPE,
                    "W65816 carry pointers with indexes", false, false)

FunctionPass *llvm::createW65816CarryPointer() {
  return new W65816CarryPointer();
}

// V as a PHI plus a constant, through steps that do not wrap; null if it is
// anything else.
static PHINode *steppedPHI(Value *V, bool Signed, int64_t &Steps) {
  Steps = 0;
  for (unsigned Depth = 0; Depth < 8; ++Depth) {
    if (auto *PN = dyn_cast<PHINode>(V))
      return PN;
    auto *Add = dyn_cast<BinaryOperator>(V);
    const APInt *C;
    if (!Add || Add->getOpcode() != Instruction::Add ||
        !match(Add->getOperand(1), m_APInt(C)) ||
        !(Signed ? Add->hasNoSignedWrap() : Add->hasNoUnsignedWrap()))
      return nullptr;
    Steps += Signed ? C->getSExtValue() : (int64_t)C->getZExtValue();
    V = Add->getOperand(0);
  }
  return nullptr;
}

static bool matchAccess(Instruction &I, const DataLayout &DL, Key &K,
                        Access &A) {
  auto *GEP = dyn_cast<GetElementPtrInst>(&I);
  if (!GEP || GEP->getNumIndices() != 1 || GEP->getType()->isVectorTy())
    return false;
  Value *Base = GEP->getPointerOperand();
  if (isa<Constant>(Base) || isa<AllocaInst>(Base->stripPointerCasts()))
    return false;
  auto *Ext = dyn_cast<CastInst>(GEP->getOperand(1));
  if (!Ext || (!isa<SExtInst>(Ext) && !isa<ZExtInst>(Ext)) ||
      !Ext->getSrcTy()->isIntegerTy(16) || !Ext->getDestTy()->isIntegerTy(32))
    return false;
  TypeSize Size = DL.getTypeAllocSize(GEP->getSourceElementType());
  if (Size.isScalable() || Size.getFixedValue() == 0 ||
      Size.getFixedValue() > 0x7FFF)
    return false;
  // A `zext nneg` is a sext as well, and that is what a signed index's steps
  // promise.
  auto *ZExt = dyn_cast<ZExtInst>(Ext);
  K = {Base, Size.getFixedValue(), !ZExt || ZExt->hasNonNeg()};
  A = {GEP, Ext->getOperand(0)};
  return true;
}

// Where to work out &Base[Root], needed at the end of Pred: outside every
// loop that changes neither.
static BasicBlock *rootBlock(BasicBlock *Pred, Value *Root, Value *Base,
                             const LoopInfo &LI) {
  while (const Loop *L = LI.getLoopFor(Pred)) {
    BasicBlock *Before = L->getLoopPreheader();
    if (!Before || !L->isLoopInvariant(Root) || !L->isLoopInvariant(Base))
      break;
    Pred = Before;
  }
  return Pred;
}

// All index PHIs that From is made of or feeds from.  False if there are too
// many or the base is not there yet at one of them.
bool W65816CarryPointer::collect(PHINode *From, const Key &K,
                                 const DominatorTree &DT,
                                 SmallSetVector<PHINode *, 8> &PHIs) const {
  PHIs.insert(From);
  for (unsigned I = 0; I < PHIs.size(); ++I) {
    PHINode *PN = PHIs[I];
    // The base must come before the PHI's block, and so before every edge
    // into it.  Then no trip round a loop can change it under the web.
    if (auto *Def = dyn_cast<Instruction>(K.Base))
      if (!DT.properlyDominates(Def->getParent(), PN->getParent()))
        return false;
    int64_t Steps;
    for (Value *In : PN->incoming_values())
      if (PHINode *Next = steppedPHI(In, K.Signed, Steps))
        PHIs.insert(Next);
    if (PHIs.size() > MaxPHIs)
      return false;
  }
  return true;
}

// Is there an access in an inner loop whose index comes from an outer loop's
// PHI, with no address left to work out in that outer loop?
bool W65816CarryPointer::worthIt(ArrayRef<Access> Uses,
                                 const SmallSetVector<PHINode *, 8> &PHIs,
                                 bool Signed, const LoopInfo &LI) const {
  auto headerPHI = [&](const Loop *L) {
    return any_of(PHIs, [&](PHINode *PN) {
      return PN->getParent() == L->getHeader();
    });
  };
  for (const Access &A : Uses) {
    int64_t Steps;
    PHINode *PN = steppedPHI(A.Index, Signed, Steps);
    if (!PN || !PHIs.contains(PN))
      continue;
    const Loop *L = LI.getLoopFor(A.GEP->getParent());
    if (!L || !headerPHI(L))
      continue;
    const Loop *Outer = L->getParentLoop();
    while (Outer && !headerPHI(Outer))
      Outer = Outer->getParentLoop();
    if (!Outer)
      continue;
    bool RootInside = any_of(PHIs, [&](PHINode *P) {
      for (unsigned I = 0, E = P->getNumIncomingValues(); I != E; ++I)
        if (!steppedPHI(P->getIncomingValue(I), Signed, Steps) &&
            Outer->contains(P->getIncomingBlock(I)))
          return true;
      return false;
    });
    if (!RootInside)
      return true;
  }
  return false;
}

bool W65816CarryPointer::runOnFunction(Function &F) {
  static const bool Disabled = getenv("W65816_DISABLE_CARRY_POINTER");
  if (Disabled || skipFunction(F))
    return false;
  const LoopInfo &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
  if (none_of(LI, [](const Loop *L) { return !L->isInnermost(); }))
    return false;
  const DominatorTree &DT =
      getAnalysis<DominatorTreeWrapperPass>().getDomTree();
  const DataLayout &DL = F.getDataLayout();

  SmallVector<std::pair<Key, SmallVector<Access, 4>>, 4> Groups;
  for (Instruction &I : instructions(F)) {
    Key K;
    Access A;
    if (!DT.isReachableFromEntry(I.getParent()) || !matchAccess(I, DL, K, A))
      continue;
    auto *G = find_if(Groups, [&](const auto &G) { return G.first == K; });
    if (G == Groups.end()) {
      Groups.push_back({K, {}});
      G = &Groups.back();
    }
    G->second.push_back(A);
  }

  bool Changed = false;
  Type *I8 = Type::getInt8Ty(F.getContext());
  Type *I32 = Type::getInt32Ty(F.getContext());
  for (auto &[K, Uses] : Groups) {
    DenseMap<PHINode *, PHINode *> Pointer;
    for (const Access &First : Uses) {
      int64_t Steps;
      PHINode *From = steppedPHI(First.Index, K.Signed, Steps);
      if (!From || Pointer.count(From))
        continue;
      SmallSetVector<PHINode *, 8> PHIs;
      if (!collect(From, K, DT, PHIs) ||
          any_of(PHIs, [&](PHINode *PN) { return Pointer.count(PN); }) ||
          !worthIt(Uses, PHIs, K.Signed, LI))
        continue;

      for (PHINode *PN : PHIs)
        Pointer[PN] =
            PHINode::Create(K.Base->getType(), PN->getNumIncomingValues(),
                            PN->getName() + ".ptr", PN->getIterator());
      for (PHINode *PN : PHIs) {
        for (unsigned I = 0, E = PN->getNumIncomingValues(); I != E; ++I) {
          BasicBlock *Pred = PN->getIncomingBlock(I);
          Value *In = PN->getIncomingValue(I);
          PHINode *New = Pointer[PN];
          // A block may be there twice, for a switch: one value then.
          if (int Seen = New->getBasicBlockIndex(Pred); Seen >= 0) {
            New->addIncoming(New->getIncomingValue(Seen), Pred);
            continue;
          }
          IRBuilder<> B(Pred->getTerminator());
          Value *P;
          if (PHINode *Src = steppedPHI(In, K.Signed, Steps)) {
            P = Pointer[Src];
            if (Steps)
              P = B.CreateGEP(I8, P, B.getInt32((int32_t)(Steps * K.Size)));
          } else {
            B.SetInsertPoint(rootBlock(Pred, In, K.Base, LI)->getTerminator());
            Value *Ext = K.Signed ? B.CreateSExt(In, I32) : B.CreateZExt(In, I32);
            P = B.CreateGEP(ArrayType::get(I8, K.Size), K.Base, Ext);
          }
          New->addIncoming(P, Pred);
        }
      }
      Changed = true;
    }

    for (const Access &A : Uses) {
      int64_t Steps;
      PHINode *Src = steppedPHI(A.Index, K.Signed, Steps);
      auto It = Src ? Pointer.find(Src) : Pointer.end();
      if (It == Pointer.end())
        continue;
      IRBuilder<> B(A.GEP);
      Value *P = It->second;
      if (Steps)
        P = B.CreateGEP(I8, P, B.getInt32((int32_t)(Steps * K.Size)));
      auto *Ext = cast<Instruction>(A.GEP->getOperand(1));
      A.GEP->replaceAllUsesWith(P);
      A.GEP->eraseFromParent();
      if (Ext->use_empty())
        Ext->eraseFromParent();
    }
  }
  return Changed;
}
