//===-- W65816UnLSR.cpp - Undo LSR for global-array pointer-walks --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// Post-LSR IR pass.  LSR converts `for (i; i<n; i++) arr[i]` loops into
// pointer-walking:
//
//   %lsr.iv1 = phi ptr [@arr, ...], [%scevgep, ...]
//   %lsr.iv  = phi i16 [%n, ...], [%lsr.iv.next, ...]
//   %v = load i16, ptr %lsr.iv1
//   %scevgep = getelementptr i8, ptr %lsr.iv1, i32 stride
//   %lsr.iv.next = add i16 %lsr.iv, -1
//
// On the W65816 this is a regression: pointer-deref needs the 24-bit
// `[dp],Y` addressing (sets up $E0/$E2 each iter), whereas indexed
// access via `lda <global>, X` is 3 bytes / 5 cyc DBR-relative.  The
// LDA_AbsX SDAG combine recognizes `(load (add Wrapper, idx))` but
// LSR has destroyed that shape.
//
// This pass detects the shape and converts back: introduce a forward
// counter PHI (0, 1, 2, ...), replace loads/stores through the pointer
// PHI with indexed GEPs `getelementptr T, @global, %i`.  The old pointer
// PHI becomes dead and is DCE'd.  The existing count-down counter PHI
// stays as the loop control.
//
// Restrictions:
//  * Pointer PHI's initial value must be a `GlobalAddress` (otherwise
//    it might point at a non-DBR-bank object, and our combine doesn't
//    fire / produces wrong code).
//  * Pointer PHI must have exactly two incoming values (header + latch).
//  * Pointer PHI's only uses must be the stride GEP and loads/stores.
//  * Stride must be a positive constant.
//  * The loop must have an existing trip-count counter so we don't
//    introduce extra register pressure.
//
// Four more things LSR leaves behind are put right here; see orderTests,
// reuseValues, shareIndex and dropCounters below.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/IR/Dominators.h"
#include "llvm/InitializePasses.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/Pass.h"
#include "llvm/Support/Debug.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-un-lsr"

namespace {

class W65816UnLSR : public FunctionPass {
public:
  static char ID;
  W65816UnLSR() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 undo LSR pointer-walk for global-array access";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<LoopInfoWrapperPass>();
    AU.addRequired<DominatorTreeWrapperPass>();
    AU.addRequired<ScalarEvolutionWrapperPass>();
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override;

private:
  bool processLoop(Loop *L);
  bool processCounterToPtrPHIs(Loop *L, DominatorTree &DT);
  bool reuseValues(Loop *L, DominatorTree &DT, ScalarEvolution &SE);
  bool shareIndex(Loop *L, ScalarEvolution &SE);
  bool dropCounters(Loop *L, DominatorTree &DT, ScalarEvolution &SE);
};

} // namespace

char W65816UnLSR::ID = 0;

INITIALIZE_PASS_BEGIN(W65816UnLSR, DEBUG_TYPE,
                      "W65816 undo LSR for global-array", false, false)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(DominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ScalarEvolutionWrapperPass)
INITIALIZE_PASS_END(W65816UnLSR, DEBUG_TYPE,
                    "W65816 undo LSR for global-array", false, false)

FunctionPass *llvm::createW65816UnLSR() { return new W65816UnLSR(); }

static bool orderTests(Loop *L);

bool W65816UnLSR::runOnFunction(Function &F) {
  if (F.hasOptNone())
    return false;
  LoopInfo &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
  DominatorTree &DT = getAnalysis<DominatorTreeWrapperPass>().getDomTree();
  bool Changed = false;
  for (Loop *L : LI) {
    Changed |= processLoop(L);
    Changed |= processCounterToPtrPHIs(L, DT);
    SmallVector<Loop *, 4> Worklist(L->begin(), L->end());
    while (!Worklist.empty()) {
      Loop *Sub = Worklist.pop_back_val();
      Changed |= processLoop(Sub);
      Changed |= processCounterToPtrPHIs(Sub, DT);
      Worklist.append(Sub->begin(), Sub->end());
    }
  }
  // The rewrites above did not tell scalar evolution what they did.
  auto &SE = getAnalysis<ScalarEvolutionWrapperPass>().getSE();
  if (Changed)
    SE.forgetAllLoops();
  static const bool NoReuse = getenv("W65816_DISABLE_REUSE_VALUES");
  static const bool NoShare = getenv("W65816_DISABLE_SHARE_INDEX");
  static const bool NoDrop = getenv("W65816_DISABLE_DROP_COUNTERS");
  for (Loop *L : LI.getLoopsInPreorder()) {
    Changed |= orderTests(L);
    if (!NoReuse)
      Changed |= reuseValues(L, DT, SE);
    if (!NoShare)
      Changed |= shareIndex(L, SE);
    if (!NoDrop)
      Changed |= dropCounters(L, DT, SE);
  }
  return Changed;
}


// LSR writes some of the tests that end a loop as `n == i`.  CounterFold looks
// for the counter on the left, and selection compares what is on the left, in
// A, with the right: there the counter has just been stepped.
static bool orderTests(Loop *L) {
  bool Changed = false;
  SmallVector<BasicBlock *, 4> Exiting;
  L->getExitingBlocks(Exiting);
  for (BasicBlock *BB : Exiting) {
    auto *Br = dyn_cast<CondBrInst>(BB->getTerminator());
    auto *Cmp = Br ? dyn_cast<ICmpInst>(Br->getCondition()) : nullptr;
    if (!Cmp || isa<Constant>(Cmp->getOperand(1)) ||
        !L->isLoopInvariant(Cmp->getOperand(0)) ||
        L->isLoopInvariant(Cmp->getOperand(1)))
      continue;
    Cmp->swapOperands();
    Changed = true;
  }
  return Changed;
}


// The one instruction that steps PN, a counter of L that nothing but PN reads,
// or null.
static Instruction *onlyStep(PHINode &PN, Loop *L) {
  if (PN.getNumIncomingValues() != 2 || !L->getLoopLatch() ||
      !L->getLoopPreheader())
    return nullptr;
  auto *Next =
      dyn_cast<Instruction>(PN.getIncomingValueForBlock(L->getLoopLatch()));
  if (!Next || !L->contains(Next) || !Next->hasOneUse() ||
      !(Next->getOpcode() == Instruction::Add ||
        isa<GetElementPtrInst>(Next)) ||
      Next->getOperand(0) != &PN)
    return nullptr;
  return Next;
}


static void eraseCounter(PHINode *PN, Instruction *Next, ScalarEvolution &SE) {
  SE.forgetValue(PN);
  PN->replaceAllUsesWith(PoisonValue::get(PN->getType()));
  PN->eraseFromParent();
  Next->eraseFromParent();
}


// LSR gives an inner loop's start and step counters of their own in the outer
// loop, also when the outer loop's body works out the very same values:
//
//   for (i = 0; i < n; i++) { p = i+i+3; for (k = i+p; k < n; k += p) ... }
//
// got one counter stepping by 3 for i+p and one stepping by 2 for p.  Such a
// counter goes, where the value it duplicates is there at every use.
bool W65816UnLSR::reuseValues(Loop *L, DominatorTree &DT,
                              ScalarEvolution &SE) {
  bool Changed = false;
  for (PHINode &PN : make_early_inc_range(L->getHeader()->phis())) {
    if (!SE.isSCEVable(PN.getType()))
      continue;
    Instruction *Next = onlyStep(PN, L);
    if (!Next || PN.hasOneUse())
      continue;
    const SCEV *S = SE.getSCEV(&PN);
    auto *AR = dyn_cast<SCEVAddRecExpr>(S);
    if (!AR || AR->getLoop() != L)
      continue;
    auto servesAll = [&](Instruction *I) {
      return all_of(PN.uses(), [&](Use &U) {
        auto *UI = cast<Instruction>(U.getUser());
        return UI == Next || (L->contains(UI) && DT.dominates(I, U));
      });
    };
    Instruction *Same = nullptr;
    SmallVector<Instruction *, 4> Flagged;
    for (BasicBlock *BB : L->blocks()) {
      for (Instruction &I : *BB) {
        if (isa<PHINode>(I) || &I == Next || I.getType() != PN.getType())
          continue;
        Flagged.clear();
        if (SE.getSCEV(&I) == S && servesAll(&I) &&
            SE.canReuseInstruction(S, &I, Flagged)) {
          Same = &I;
          break;
        }
      }
      if (Same)
        break;
    }
    if (!Same)
      continue;
    for (Instruction *I : Flagged) {
      I->dropPoisonGeneratingAnnotations();
      SE.forgetValue(I);
    }
    PN.replaceUsesWithIf(Same, [&](Use &U) { return U.getUser() != Next; });
    eraseCounter(&PN, Next, SE);
    Changed = true;
  }
  return Changed;
}


// Far pointers that step together, `d[x] = (d[x] & m[x]) | s[x]`, each cost
// `inc lo ; bne ; inc hi` a turn.  With one 16-bit index in Y they stand still:
// `lda [d],y`.  Y counts unsigned from the pointer's start, across banks, so it
// only takes the walk to be shorter than 64 KB.
//
// It pays when the starts have direct-page homes for the loop, as an outer
// loop's variables get.  One that is an argument would be copied from its
// stack slot to a pointer for every access, which costs more than the steps do
// -- unless the loop makes calls, when a walking pointer needs that copy too.
bool W65816UnLSR::shareIndex(Loop *L, ScalarEvolution &SE) {
  BasicBlock *Header = L->getHeader();
  if (!L->isInnermost() || !L->getLoopPreheader() || !L->getLoopLatch())
    return false;

  // Pointers that are only read and written through, by their step.
  SmallMapVector<int64_t, SmallVector<PHINode *, 4>, 2> ByStep;
  for (PHINode &PN : Header->phis()) {
    if (!PN.getType()->isPointerTy())
      continue;
    Instruction *Next = onlyStep(PN, L);
    auto *AR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(&PN));
    if (!Next || !AR || AR->getLoop() != L || !AR->isAffine())
      continue;
    auto *Step = dyn_cast<SCEVConstant>(AR->getStepRecurrence(SE));
    if (!Step || !Step->getAPInt().isStrictlyPositive())
      continue;
    if (all_of(PN.users(), [&](User *U) {
          Type *T = isa<LoadInst>(U) || isa<StoreInst>(U)
                        ? getLoadStoreType(U)
                        : nullptr;
          return U == Next ||
                 (T && getLoadStorePointerOperand(U) == &PN &&
                  (T->isIntegerTy(8) || T->isIntegerTy(16)) &&
                  !(isa<StoreInst>(U) && U->getOperand(0) == &PN));
        }))
      ByStep[Step->getAPInt().getZExtValue()].push_back(&PN);
  }
  bool Calls = any_of(L->blocks(), [](BasicBlock *BB) {
    return any_of(*BB, [](Instruction &I) {
      return isa<CallBase>(I) && !isa<IntrinsicInst>(I);
    });
  });

  bool Changed = false;
  Type *I8 = Type::getInt8Ty(Header->getContext());
  Type *I16 = Type::getInt16Ty(Header->getContext());
  Type *I32 = Type::getInt32Ty(Header->getContext());
  for (auto &[Step, Walks] : ByStep) {
    if (Walks.size() < 2 ||
        (!Calls && !all_of(Walks, [&](PHINode *PN) {
          return isa<Instruction>(
              PN->getIncomingValueForBlock(L->getLoopPreheader()));
        })))
      continue;
    const SCEV *Back = SE.getSymbolicMaxBackedgeTakenCount(L);
    if (isa<SCEVCouldNotCompute>(Back))
      return Changed;
    uint64_t Turns = SE.getUnsignedRangeMax(SE.applyLoopGuards(Back, L))
                         .getLimitedValue(0x10000);
    if (Turns * Step > 0xFFFF)
      continue;
    IRBuilder<> B(Header, Header->begin());
    PHINode *Index = B.CreatePHI(I16, 2, "unlsr.y");
    Index->addIncoming(ConstantInt::get(I16, 0), L->getLoopPreheader());
    B.SetInsertPoint(L->getLoopLatch()->getTerminator());
    Index->addIncoming(B.CreateAdd(Index, ConstantInt::get(I16, Step)),
                       L->getLoopLatch());
    for (PHINode *PN : Walks) {
      Value *Start = PN->getIncomingValueForBlock(L->getLoopPreheader());
      auto *Next = cast<Instruction>(
          PN->getIncomingValueForBlock(L->getLoopLatch()));
      for (Use &U : make_early_inc_range(PN->uses())) {
        auto *I = cast<Instruction>(U.getUser());
        if (I == Next)
          continue;
        B.SetInsertPoint(I);
        U.set(B.CreateGEP(I8, Start, B.CreateZExt(Index, I32)));
      }
      eraseCounter(PN, Next, SE);
    }
    Changed = true;
  }
  return Changed;
}


// `while (*p) p++; return p - s;` comes out of LSR with a counter for the
// length next to the walking pointer, to save a subtraction once the loop is
// over.  Here every counter is a word in memory, stepped each turn, so the
// subtraction it is: a counter only read after the loop goes where a pointer
// the loop reads or writes through takes the same steps.
bool W65816UnLSR::dropCounters(Loop *L, DominatorTree &DT,
                               ScalarEvolution &SE) {
  BasicBlock *Pre = L->getLoopPreheader(), *Latch = L->getLoopLatch();
  BasicBlock *Exit = L->getUniqueExitBlock();
  if (!Pre || !Latch || !Exit || Exit->isEHPad() ||
      !all_of(predecessors(Exit), [&](BasicBlock *B) { return L->contains(B); }))
    return false;
  auto stepOf = [&](PHINode &PN, Instruction *&Next) -> const APInt * {
    if (PN.getNumIncomingValues() != 2)
      return nullptr;
    Next = dyn_cast<Instruction>(PN.getIncomingValueForBlock(Latch));
    if (!Next || !L->contains(Next) || Next->getOperand(0) != &PN ||
        Next->getNumOperands() != 2)
      return nullptr;
    auto *GEP = dyn_cast<GetElementPtrInst>(Next);
    if (GEP ? !GEP->getSourceElementType()->isIntegerTy(8)
            : Next->getOpcode() != Instruction::Add)
      return nullptr;
    auto *C = dyn_cast<ConstantInt>(Next->getOperand(1));
    return C ? &C->getValue() : nullptr;
  };

  // The walking pointer.  An access in the header: every way out of the loop
  // comes after one, so the pointer is neither undef nor poison there.
  auto isWalk = [&](PHINode &PN) {
    return PN.getType()->isPointerTy() &&
           PN.getType()->getPointerAddressSpace() == 0 &&
           any_of(PN.users(), [&](User *U) {
             return getLoadStorePointerOperand(U) == &PN &&
                    cast<Instruction>(U)->getParent() == L->getHeader();
           });
  };
  bool Changed = false;
  for (PHINode &PN : make_early_inc_range(L->getHeader()->phis())) {
    Instruction *Next = nullptr;
    if (!PN.getType()->isIntegerTy(16) && !PN.getType()->isIntegerTy(32))
      continue;
    const APInt *Step = stepOf(PN, Next);
    if (!Step)
      continue;
    // Read outside only, where the exit block can stand in for it.
    SmallVector<Use *, 4> Uses;
    bool Ok = true;
    for (Instruction *V : {cast<Instruction>(&PN), Next})
      for (Use &U : V->uses()) {
        auto *UI = cast<Instruction>(U.getUser());
        if (UI == &PN || UI == Next)
          continue;
        auto *P = dyn_cast<PHINode>(UI);
        BasicBlock *At = P ? P->getIncomingBlock(U) : UI->getParent();
        // A PHI in the exit block itself takes the value on the edge.
        Ok &= !L->contains(UI) && DT.dominates(Exit, At);
        Uses.push_back(&U);
      }
    if (!Ok || Uses.empty())
      continue;
    PHINode *Walk = nullptr;
    Instruction *WalkNext = nullptr;
    for (PHINode &W : L->getHeader()->phis()) {
      const APInt *S = isWalk(W) ? stepOf(W, WalkNext) : nullptr;
      if (S && S->getSExtValue() == Step->getSExtValue() &&
          DT.dominates(WalkNext, Exit)) {
        Walk = &W;
        break;
      }
    }
    if (!Walk)
      continue;

    // counter = pointer - its start + the counter's start
    WalkNext->dropPoisonGeneratingFlags();
    IRBuilder<> B(Exit, Exit->getFirstInsertionPt());
    Type *I32 = B.getInt32Ty(), *Ty = PN.getType();
    auto number = [&](Value *Ptr) {
      return B.CreateTrunc(B.CreatePtrToInt(Ptr, I32), Ty);
    };
    Value *From = number(Walk->getIncomingValueForBlock(Pre));
    Value *Start = PN.getIncomingValueForBlock(Pre);
    auto after = [&](Instruction *Ptr) {
      return B.CreateAdd(B.CreateSub(number(Ptr), From), Start);
    };
    Value *OfPN = nullptr, *OfNext = nullptr;
    for (Use *U : Uses) {
      bool IsNext = U->get() == Next;
      Value *&V = IsNext ? OfNext : OfPN;
      if (!V)
        V = after(IsNext ? WalkNext : Walk);
      U->set(V);
    }
    eraseCounter(&PN, Next, SE);
    SE.forgetLoop(L);
    Changed = true;
  }
  return Changed;
}


// strcpy-style undo: LSR converts two pointer PHIs (`src.addr.0` and
// `d.0` each stepping by 1) into a single counter PHI (`lsr.iv`) plus
// GEPs `(base, counter)` per iter.  On 65816 the counter+GEP form
// each iter does i32 (base + counter) on each pointer — much more
// expensive than just incrementing two i16 pointer PHIs.
//
// Pattern (post-LSR):
//   %lsr.iv = phi i32 [0, %entry], [%lsr.iv.next, %latch]
//   %scevgep_i = getelementptr i8, ptr %base_i, i32 %lsr.iv  (for each base_i)
//   ... loads/stores via %scevgep_i ...
//   %lsr.iv.next = add i32 %lsr.iv, 1
//
// Where each %base_i is loop-invariant (typically a function arg).
//
// Rewrite: for each base_i, introduce a pointer PHI that strides by 1
// per iter.  Replace %scevgep_i with the new pointer PHI.  If counter
// has no other uses, eliminate it.
bool W65816UnLSR::processCounterToPtrPHIs(Loop *L, DominatorTree &DT) {
  BasicBlock *Header = L->getHeader();
  BasicBlock *Latch = L->getLoopLatch();
  BasicBlock *Preheader = L->getLoopPreheader();
  if (!Latch || !Preheader) return false;

  // Find an integer counter PHI starting at 0 with step +1.
  PHINode *Counter = nullptr;
  Value *CounterNext = nullptr;
  for (PHINode &PN : Header->phis()) {
    if (!PN.getType()->isIntegerTy()) continue;
    if (PN.getNumIncomingValues() != 2) continue;
    Value *Init = nullptr, *Step = nullptr;
    for (unsigned i = 0; i < PN.getNumIncomingValues(); ++i) {
      BasicBlock *Pred = PN.getIncomingBlock(i);
      if (L->contains(Pred)) Step = PN.getIncomingValue(i);
      else                    Init = PN.getIncomingValue(i);
    }
    if (!Init || !Step) continue;
    auto *InitCI = dyn_cast<ConstantInt>(Init);
    if (!InitCI || !InitCI->isZero()) continue;
    auto *StepBO = dyn_cast<BinaryOperator>(Step);
    if (!StepBO || StepBO->getOpcode() != Instruction::Add) continue;
    Value *Other = nullptr;
    if (StepBO->getOperand(0) == &PN) Other = StepBO->getOperand(1);
    else if (StepBO->getOperand(1) == &PN) Other = StepBO->getOperand(0);
    if (!Other) continue;
    auto *StepCI = dyn_cast<ConstantInt>(Other);
    if (!StepCI || !StepCI->isOne()) continue;
    Counter = &PN;
    CounterNext = StepBO;
    break;
  }
  if (!Counter) return false;

  // Find GEPs `getelementptr i8, %base, %counter` (or %counter.next)
  // where base is loop-invariant.  Collect them and verify the counter
  // has no OTHER uses outside this pattern.
  SmallVector<GetElementPtrInst *, 4> GEPs;
  for (User *U : Counter->users()) {
    if (U == CounterNext) continue;
    auto *GEP = dyn_cast<GetElementPtrInst>(U);
    if (!GEP) return false;
    if (GEP->getNumIndices() != 1) return false;
    if (GEP->getOperand(1) != Counter) return false;
    Value *Base = GEP->getPointerOperand();
    // base must be loop-invariant.  Instructions inside the loop fail;
    // arguments and globals are always invariant.
    if (auto *BaseI = dyn_cast<Instruction>(Base)) {
      if (L->contains(BaseI)) return false;
      // Base becomes the pointer-PHI's preheader incoming value, so it must
      // dominate the preheader's terminator (the edge into the header).  A
      // value merely OUTSIDE the loop is not guaranteed to: a compound loop
      // guard (a && b) can define an invariant GEP on a sibling path that
      // reaches the preheader without dominating it.  Emitting a PHI with a
      // non-dominating incoming there fails the verifier ("Instruction does
      // not dominate all uses"), so skip the transform for this loop instead.
      if (!DT.dominates(BaseI, Preheader->getTerminator())) return false;
    }
    if (!Base->getType()->isPointerTy()) return false;
    // Only handle the i8 element type (byte stride).  Other strides
    // would need different ptr-PHI step values.
    if (!GEP->getSourceElementType()->isIntegerTy(8)) return false;
    GEPs.push_back(GEP);
  }
  // Also accept if CounterNext is used as a GEP index (sometimes LSR
  // uses the post-increment value).  Walk those too.
  for (User *U : CounterNext->users()) {
    if (U == Counter) continue;
    auto *GEP = dyn_cast<GetElementPtrInst>(U);
    if (GEP) {
      // Bail if CounterNext is used as a GEP index — we'd need to add
      // a +1 offset to the new pointer PHI to match.  Keep this simple
      // for now: only handle uses of Counter, not CounterNext.
      if (GEP->getNumIndices() == 1 && GEP->getOperand(1) == CounterNext)
        return false;
    }
    // Allow icmp / branch / other non-GEP uses of CounterNext — those
    // are the loop's exit test, fine to leave alone.
  }
  if (GEPs.empty()) return false;

  // For each unique base, build a pointer PHI.
  LLVMContext &Ctx = Header->getContext();
  Type *I8 = Type::getInt8Ty(Ctx);
  DenseMap<Value *, PHINode *> BasePhis;
  for (GetElementPtrInst *GEP : GEPs) {
    Value *Base = GEP->getPointerOperand();
    if (BasePhis.count(Base)) continue;
    IRBuilder<> B(&Header->front());
    PHINode *PtrPHI = B.CreatePHI(Base->getType(), 2, "unlsr.ptr");
    PtrPHI->addIncoming(Base, Preheader);
    // Build the step GEP in the latch (just before terminator).
    IRBuilder<> BL(Latch->getTerminator());
    Value *PtrNext = BL.CreateGEP(I8, PtrPHI,
                                   ConstantInt::get(Type::getInt16Ty(Ctx), 1),
                                   "unlsr.ptr.next");
    PtrPHI->addIncoming(PtrNext, Latch);
    BasePhis[Base] = PtrPHI;
  }

  // Replace each GEP's uses with the corresponding pointer PHI.
  for (GetElementPtrInst *GEP : GEPs) {
    GEP->replaceAllUsesWith(BasePhis[GEP->getPointerOperand()]);
  }
  // Erase the now-dead GEPs.
  for (GetElementPtrInst *GEP : GEPs) {
    if (GEP->use_empty()) GEP->eraseFromParent();
  }

  // If counter has no other uses (besides CounterNext and the latch
  // incoming), eliminate it.  CounterNext might still be used by the
  // exit test — leave that alone.
  bool counterDead = true;
  for (User *U : Counter->users()) {
    if (U == CounterNext) continue;
    counterDead = false;
    break;
  }
  if (counterDead) {
    // CounterNext might be used by other PHIs / icmp.  Don't erase if so.
    bool counterNextHasOtherUses = false;
    for (User *U : CounterNext->users()) {
      if (U == Counter) continue;
      counterNextHasOtherUses = true;
      break;
    }
    if (!counterNextHasOtherUses) {
      Type *IntT = Counter->getType();
      cast<Instruction>(CounterNext)->replaceAllUsesWith(
          UndefValue::get(IntT));
      Counter->replaceAllUsesWith(UndefValue::get(IntT));
      cast<Instruction>(CounterNext)->eraseFromParent();
      Counter->eraseFromParent();
    }
  }
  return true;
}

bool W65816UnLSR::processLoop(Loop *L) {
  BasicBlock *Header = L->getHeader();
  BasicBlock *Latch = L->getLoopLatch();
  if (!Latch)
    return false;
  // Single-block loops are fine (header == latch).

  // Find a pointer PHI whose initial value is a GlobalAddress and whose
  // latch-incoming is a constant-stride GEP off itself.
  SmallVector<PHINode *, 4> Candidates;
  for (PHINode &PN : Header->phis()) {
    if (!PN.getType()->isPointerTy()) continue;
    if (PN.getNumIncomingValues() != 2) continue;
    Candidates.push_back(&PN);
  }

  bool Changed = false;
  for (PHINode *PtrPHI : Candidates) {
    // Identify which incoming is from the preheader vs the latch.
    Value *InitVal = nullptr;
    Value *StepVal = nullptr;
    for (unsigned i = 0; i < PtrPHI->getNumIncomingValues(); ++i) {
      BasicBlock *Pred = PtrPHI->getIncomingBlock(i);
      Value *Inc = PtrPHI->getIncomingValue(i);
      if (L->contains(Pred))
        StepVal = Inc;
      else
        InitVal = Inc;
    }
    if (!InitVal || !StepVal) continue;

    // InitVal must be a GlobalAddress (GlobalVariable).  Could relax to
    // any constant base, but globals are the only case our combine
    // handles correctly.
    auto *InitGV = dyn_cast<GlobalVariable>(InitVal);
    if (!InitGV) continue;

    // StepVal must be a `getelementptr i8, %PtrPHI, ConstantInt`.
    auto *StepGEP = dyn_cast<GetElementPtrInst>(StepVal);
    if (!StepGEP) continue;
    if (StepGEP->getPointerOperand() != PtrPHI) continue;
    if (StepGEP->getNumIndices() != 1) continue;
    auto *StrideCI = dyn_cast<ConstantInt>(StepGEP->getOperand(1));
    if (!StrideCI) continue;
    int64_t StrideBytes = StrideCI->getSExtValue();
    if (StrideBytes <= 0) continue;
    // Determine element type for the indexed GEP.  Walk all loads/
    // stores through PtrPHI; require they all access the same primitive
    // type whose size equals StrideBytes (typical: i16 array → stride 2).
    Type *ElemTy = nullptr;
    SmallVector<Instruction *, 4> Accesses;
    bool ok = true;
    for (User *U : PtrPHI->users()) {
      if (U == StepGEP) continue;
      if (auto *LD = dyn_cast<LoadInst>(U)) {
        if (LD->getPointerOperand() != PtrPHI) { ok = false; break; }
        Type *T = LD->getType();
        if (!T->isIntegerTy()) { ok = false; break; }
        if (!ElemTy) ElemTy = T;
        else if (ElemTy != T) { ok = false; break; }
        Accesses.push_back(LD);
        continue;
      }
      if (auto *ST = dyn_cast<StoreInst>(U)) {
        if (ST->getPointerOperand() != PtrPHI) { ok = false; break; }
        Type *T = ST->getValueOperand()->getType();
        if (!T->isIntegerTy()) { ok = false; break; }
        if (!ElemTy) ElemTy = T;
        else if (ElemTy != T) { ok = false; break; }
        Accesses.push_back(ST);
        continue;
      }
      // Any other use → bail.
      ok = false;
      break;
    }
    if (!ok || !ElemTy || Accesses.empty()) continue;
    Module &M = *Header->getModule();
    const DataLayout &DL = M.getDataLayout();
    uint64_t ElemBytes = DL.getTypeAllocSize(ElemTy);
    if ((int64_t)ElemBytes != StrideBytes) continue;

    // We have a clean global-array pointer-walk.  Build a forward
    // counter PHI starting at 0, incrementing by 1.  Replace the
    // pointer-PHI's loads/stores with `GEP ElemTy, @global, %i`.
    LLVMContext &Ctx = Header->getContext();
    IntegerType *I16 = Type::getInt16Ty(Ctx);
    IRBuilder<> B(&Header->front());
    PHINode *Counter = B.CreatePHI(I16, 2, "unlsr.i");
    BasicBlock *Preheader = L->getLoopPreheader();
    if (!Preheader) continue;
    Counter->addIncoming(ConstantInt::get(I16, 0), Preheader);
    // Build the counter increment in the latch, just before the
    // terminator.
    IRBuilder<> BL(Latch->getTerminator());
    Value *CounterNext = BL.CreateAdd(Counter, ConstantInt::get(I16, 1),
                                       "unlsr.i.next");
    Counter->addIncoming(CounterNext, Latch);

    // Replace each load/store with a GEP-then-load/store.
    for (Instruction *Acc : Accesses) {
      IRBuilder<> BA(Acc);
      // The counter is the element's number, never negative: zero-extended,
      // so that a GEP does not take its top bit for a sign and selection
      // keeps `lda global,x`.
      Value *Idx = BA.CreateZExt(Counter, Type::getInt32Ty(Ctx), "unlsr.idx");
      Value *Addr = BA.CreateGEP(ElemTy, InitGV, Idx, "unlsr.addr");
      if (auto *LD = dyn_cast<LoadInst>(Acc)) {
        LD->setOperand(LoadInst::getPointerOperandIndex(), Addr);
      } else if (auto *ST = dyn_cast<StoreInst>(Acc)) {
        ST->setOperand(StoreInst::getPointerOperandIndex(), Addr);
      }
    }
    // Erase the now-unused step GEP and pointer PHI.
    if (StepGEP->use_empty()) StepGEP->eraseFromParent();
    if (PtrPHI->use_empty()) PtrPHI->eraseFromParent();

    // Try to eliminate the count-down LSR counter (`%lsr.iv = phi i16
    // [%n, preheader], [%lsr.iv.next, latch]; %lsr.iv.next = add %lsr.iv,
    // -1; %exitcond = icmp eq %lsr.iv.next, 0`).  Replace the exit
    // comparison with `icmp eq %unlsr.i.next, %n`, then erase the
    // count-down chain.  Saves one i16 PHI + dec + cmp per loop.
    for (PHINode &LSR : Header->phis()) {
      if (&LSR == Counter) continue;
      if (!LSR.getType()->isIntegerTy(16)) continue;
      if (LSR.getNumIncomingValues() != 2) continue;
      // Identify preheader vs latch incomings.
      Value *LsrInit = nullptr;
      Value *LsrStep = nullptr;
      for (unsigned i = 0; i < LSR.getNumIncomingValues(); ++i) {
        BasicBlock *Pred = LSR.getIncomingBlock(i);
        if (L->contains(Pred)) LsrStep = LSR.getIncomingValue(i);
        else                    LsrInit = LSR.getIncomingValue(i);
      }
      if (!LsrInit || !LsrStep) continue;
      // %lsr.iv.next must be `add %lsr.iv, -1`.
      auto *LsrStepBO = dyn_cast<BinaryOperator>(LsrStep);
      if (!LsrStepBO || LsrStepBO->getOpcode() != Instruction::Add) continue;
      Value *OtherOp = nullptr;
      if (LsrStepBO->getOperand(0) == &LSR) OtherOp = LsrStepBO->getOperand(1);
      else if (LsrStepBO->getOperand(1) == &LSR) OtherOp = LsrStepBO->getOperand(0);
      if (!OtherOp) continue;
      auto *DecCI = dyn_cast<ConstantInt>(OtherOp);
      if (!DecCI || !DecCI->isMinusOne()) continue;
      // %lsr.iv.next typically has 2 uses: the icmp exit comparison and
      // the PHI back-edge (LSR.users includes LsrStepBO as the latch
      // incoming).  Allow that; find the icmp among the uses.
      ICmpInst *ExitCmp = nullptr;
      bool extraUse = false;
      for (User *U : LsrStepBO->users()) {
        if (U == &LSR) continue;
        if (auto *IC = dyn_cast<ICmpInst>(U)) {
          if (ExitCmp) { extraUse = true; break; }
          ExitCmp = IC;
          continue;
        }
        extraUse = true;
        break;
      }
      if (extraUse || !ExitCmp) continue;
      if (ExitCmp->getPredicate() != ICmpInst::ICMP_EQ &&
          ExitCmp->getPredicate() != ICmpInst::ICMP_NE) continue;
      Value *CmpOther = nullptr;
      if (ExitCmp->getOperand(0) == LsrStepBO)
        CmpOther = ExitCmp->getOperand(1);
      else if (ExitCmp->getOperand(1) == LsrStepBO)
        CmpOther = ExitCmp->getOperand(0);
      if (!CmpOther) continue;
      auto *CmpZero = dyn_cast<ConstantInt>(CmpOther);
      if (!CmpZero || !CmpZero->isZero()) continue;
      bool lsrOnlyIncrUse = true;
      for (User *U : LSR.users()) {
        if (U == LsrStepBO) continue;
        lsrOnlyIncrUse = false; break;
      }
      if (!lsrOnlyIncrUse) continue;
      // CounterNext was inserted just before the latch terminator, but
      // ExitCmp may live higher in the block (originally placed there
      // by LSR).  Move CounterNext to just before ExitCmp so it
      // dominates the cmp's use.
      if (auto *CounterNextI = dyn_cast<Instruction>(CounterNext))
        CounterNextI->moveBefore(ExitCmp->getIterator());
      // Replace exit comparison: icmp eq %unlsr.i.next, %lsrInit.
      ExitCmp->setOperand(0, CounterNext);
      ExitCmp->setOperand(1, LsrInit);
      // RAUW each value with undef before erasing — they have a mutual
      // reference (PHI → BO via latch-incoming, BO → PHI via add operand).
      Type *I16T = LSR.getType();
      LSR.replaceAllUsesWith(UndefValue::get(I16T));
      LsrStepBO->replaceAllUsesWith(UndefValue::get(I16T));
      LsrStepBO->eraseFromParent();
      LSR.eraseFromParent();
      break;
    }

    Changed = true;
  }
  return Changed;
}
