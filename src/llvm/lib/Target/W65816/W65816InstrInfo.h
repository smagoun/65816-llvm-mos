//===-- W65816InstrInfo.h - W65816 Instruction Information ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains the W65816 implementation of the TargetInstrInfo class.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_W65816_W65816INSTRINFO_H
#define LLVM_LIB_TARGET_W65816_W65816INSTRINFO_H

#include "W65816RegisterInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"

#define GET_INSTRINFO_HEADER
#include "W65816GenInstrInfo.inc"

namespace llvm {

class W65816Subtarget;

class W65816InstrInfo : public W65816GenInstrInfo {
  const W65816RegisterInfo RI;
  virtual void anchor();

public:
  explicit W65816InstrInfo(const W65816Subtarget &STI);

  const W65816RegisterInfo &getRegisterInfo() const { return RI; }

  void copyPhysReg(MachineBasicBlock &MBB, MachineBasicBlock::iterator I,
                   const DebugLoc &DL, Register DestReg, Register SrcReg,
                   bool KillSrc, bool RenamableDest = false,
                   bool RenamableSrc = false) const override;

  void storeRegToStackSlot(
      MachineBasicBlock &MBB, MachineBasicBlock::iterator MI, Register SrcReg,
      bool isKill, int FrameIndex, const TargetRegisterClass *RC, Register VReg,
      MachineInstr::MIFlag Flags = MachineInstr::NoFlags) const override;
  void loadRegFromStackSlot(
      MachineBasicBlock &MBB, MachineBasicBlock::iterator MI, Register DestReg,
      int FrameIdx, const TargetRegisterClass *RC, Register VReg,
      unsigned SubReg = 0,
      MachineInstr::MIFlag Flags = MachineInstr::NoFlags) const override;

  // Override the default rematerializability check to recognise LDAfi
  // from a *fixed* (immutable) frame index — i.e. an arg slot — as
  // trivially rematerializable.  Without this, the greedy allocator
  // spills arg loads to a fresh local slot the moment A is needed for
  // anything else, then reloads from the local slot at every use.
  // With it, the allocator just re-emits `LDA arg_slot,S` at each use
  // and the `STA local; LDA local; LDA local` cluster collapses to a
  // single `LDA arg_slot,S`.  Spill-slot LDAfi (regular FI) is *not*
  // rematerializable — that loads a computed value.
  bool isReMaterializableImpl(const MachineInstr &MI) const override;

  // Tell the framework which pseudos are direct stack-slot loads/stores.
  // MachineCSE, machine-licm, and peephole-opt use these hooks to elide
  // redundant store/load pairs and to hoist invariants.  Without them,
  // patterns like `STAfi A, slot; LDAfi slot, A` (introduced by the
  // greedy allocator's COPY-of-physreg expansion) survive into final
  // asm as `sta x,s; lda x,s` no-op pairs.
  Register isLoadFromStackSlot(const MachineInstr &MI,
                               int &FrameIndex) const override;
  Register isStoreToStackSlot(const MachineInstr &MI,
                              int &FrameIndex) const override;

};

} // namespace llvm

#endif
