//===-- W65816AlignAllocas.cpp - Honour over-aligned locals --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// S is byte-aligned on entry and frame lowering never realigns it, so an
// alloca's alignment says nothing about where the object lands.  The natural
// types do not care (their alignment is at most 2, and the CPU reads a word
// from any address), but `_Alignas(16) char buf[16]` is a promise the
// program can see, and the optimizer relies on it (`p | 8` for `p + 8`).
// Give such an alloca room to spare and round its address up:
//
//   %p = alloca [N x i8], align 16
//     =>
//   %r = alloca [N + 15 x i8]
//   %p = (%r + 15) & -16
//
// Only over-aligned objects pay for it, and bytes aligned to 2: that is
// __builtin_alloca(32), whose address is promised to suit any type.  (One of
// variable size is aligned where it is allocated, see ALLOCAfi.)  Runs right before instruction
// selection, at every optimization level.
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Pass.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-align-allocas"

namespace {

class W65816AlignAllocas : public FunctionPass {
public:
  static char ID;
  W65816AlignAllocas() : FunctionPass(ID) {}

  StringRef getPassName() const override {
    return "W65816 align over-aligned allocas";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override;
};

} // namespace

char W65816AlignAllocas::ID = 0;

INITIALIZE_PASS(W65816AlignAllocas, DEBUG_TYPE,
                "W65816 align over-aligned allocas", false, false)

FunctionPass *llvm::createW65816AlignAllocas() {
  return new W65816AlignAllocas();
}

// The largest alignment any type has by itself (see the data layout).
static constexpr uint64_t NaturalAlign = 2;

static bool needsRounding(const AllocaInst &AI) {
  if (AI.isSwiftError() || AI.isUsedWithInAlloca())
    return false;
  if (AI.getAlign().value() > NaturalAlign)
    return true;
  if (AI.getAlign().value() < NaturalAlign || !isa<ConstantInt>(AI.getArraySize()))
    return false;
  Type *Ty = AI.getAllocatedType();
  if (auto *Array = dyn_cast<ArrayType>(Ty))
    return Array->getElementType()->isIntegerTy(8);
  return Ty->isIntegerTy(8) && AI.isArrayAllocation();
}

bool W65816AlignAllocas::runOnFunction(Function &F) {
  SmallVector<AllocaInst *, 4> Work;
  for (Instruction &I : instructions(F))
    if (auto *AI = dyn_cast<AllocaInst>(&I))
      if (needsRounding(*AI))
        Work.push_back(AI);

  const DataLayout &DL = F.getDataLayout();
  for (AllocaInst *AI : Work) {
    // Lifetime markers only take an alloca.
    for (User *U : make_early_inc_range(AI->users()))
      if (auto *II = dyn_cast<IntrinsicInst>(U))
        if (II->isLifetimeStartOrEnd())
          II->eraseFromParent();

    uint64_t Extra = AI->getAlign().value() - 1;
    uint64_t EltSize = DL.getTypeAllocSize(AI->getAllocatedType());
    IRBuilder<> B(AI);
    Type *SizeTy = AI->getArraySize()->getType();
    Value *Bytes;
    if (auto *N = dyn_cast<ConstantInt>(AI->getArraySize())) {
      Type *I32 = B.getInt32Ty();
      Bytes = ConstantInt::get(I32, N->getZExtValue() * EltSize + Extra);
    } else {
      Bytes = B.CreateAdd(
          B.CreateMul(AI->getArraySize(), ConstantInt::get(SizeTy, EltSize)),
          ConstantInt::get(SizeTy, Extra));
    }
    AllocaInst *Raw;
    if (auto *N = dyn_cast<ConstantInt>(Bytes))
      Raw = B.CreateAlloca(ArrayType::get(B.getInt8Ty(), N->getZExtValue()),
                           AI->getAddressSpace());
    else
      Raw = B.CreateAlloca(B.getInt8Ty(), AI->getAddressSpace(), Bytes);
    Raw->setAlignment(Align(1));
    // A static alloca must stay among the entry block's allocas; the
    // address is computed where the old one stood, which dominates its uses.
    // In 16 bits: the stack is in bank 0, and the address must show that its
    // high half is 0 (32-bit arithmetic here cost enough registers to make
    // greedy run out).
    Type *I16 = B.getInt16Ty();
    Value *Lo = B.CreateTrunc(
        B.CreatePtrToInt(Raw, DL.getIntPtrType(Raw->getType())), I16);
    Lo = B.CreateAnd(B.CreateAdd(Lo, ConstantInt::get(I16, Extra)),
                     ConstantInt::getSigned(I16, -(int64_t)(Extra + 1)));
    Value *P = B.CreateIntToPtr(
        B.CreateZExt(Lo, DL.getIntPtrType(AI->getType())), AI->getType());
    P->takeName(AI);
    AI->replaceAllUsesWith(P);
    AI->eraseFromParent();
  }
  return !Work.empty();
}
