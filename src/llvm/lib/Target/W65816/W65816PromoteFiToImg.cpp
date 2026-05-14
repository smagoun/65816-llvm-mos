//===-- W65816PromoteFiToImg.cpp - Promote FrameIndex to IMG slot --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// Post-RA, pre-PEI pass.  Counts accesses to each i16-sized FrameIndex
// in the function and rewrites the top-K hottest ones to use IMG8..15
// DP slots ($C0/$C2/.../$CE) instead.  K = number of free IMG8..15
// slots (slots not already used by regalloc decisions).
//
// Why post-RA: at this point regalloc has decided which vregs live in
// physical registers vs spill slots.  The spills appear as the FI
// pseudo-opcodes (LDAfi/STAfi/ADCfi/SBCfi/ANDfi/ORAfi/EORfi/CMPfi),
// and the MFI tells us each FI's final size.  We see all the accesses
// and can safely rewrite — eliminateFrameIndex hasn't yet baked the
// offsets into SP-relative immediates.
//
// Why before W65816ImgCalleeSave: ImgCalleeSave scans the post-PromoteFi
// MIR for IMG8..15 usage and emits prologue PHA-bracketed saves +
// epilogue restores for each used slot.  Our promotion introduces
// fresh IMG8..15 references that ImgCalleeSave will then auto-cover.
//
// Per-access cost change:
//   STAfi → STA_DP : 5 cyc / 3 B → 4 cyc / 2 B (saves 1 cyc/1 B)
//   LDAfi → LDA_DP : 5 cyc / 3 B → 4 cyc / 2 B (saves 1 cyc/1 B)
//   ADCfi → ADC_DP : 5 cyc / 3 B → 4 cyc / 2 B (saves 1 cyc/1 B)
// Per-slot one-time overhead (added by ImgCalleeSave):
//   prologue save  : ~10 cyc / 6 B
//   epilogue restore: ~10 cyc / 6 B
// Net win if access_count * 1 > 20.  Threshold is 5 to leave margin.
//
// Restrictions:
//   - Only i16-sized FIs (2 bytes, offset 0).  Larger slots (i32 halves,
//     structs) are skipped.
//   - Skips fixed/variable-sized objects.
//   - Skips STA8fi (byte store needs SEP/REP wrap incompatible with
//     simple STA_DP — and DP stores 16 bits in M=0).
//   - Skips LDAfi_indY / STAfi_indY (indirect-Y form — different
//     addressing).
//
//===---------------------------------------------------------------------===//

#include "W65816.h"
#include "W65816InstrInfo.h"
#include "W65816Subtarget.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/Support/Debug.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-promote-fi-to-img"


namespace {


class W65816PromoteFiToImg : public MachineFunctionPass {
public:
  static char ID;
  W65816PromoteFiToImg() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override {
    return "W65816 promote FrameIndex to IMG8..15 DP slot";
  }
  bool runOnMachineFunction(MachineFunction &MF) override;
};


} // namespace


char W65816PromoteFiToImg::ID = 0;

INITIALIZE_PASS(W65816PromoteFiToImg, DEBUG_TYPE,
                "W65816 promote FI to IMG", false, false)


FunctionPass *llvm::createW65816PromoteFiToImg() {
  return new W65816PromoteFiToImg();
}


// Returns the operand index of the FrameIndex for the given FI pseudo
// opcode, or -1 if this opcode isn't a promotable FI carrier.
static int getFiOperandIdx(unsigned Opc) {
  switch (Opc) {
  case W65816::LDAfi:                                   return 1;
  case W65816::STAfi:                                   return 1;
  case W65816::CMPfi:                                   return 1;
  case W65816::ADCfi:
  case W65816::SBCfi:
  case W65816::ANDfi:
  case W65816::ORAfi:
  case W65816::EORfi:                                   return 2;
  default:                                              return -1;
  }
}


// Map a promotable FI pseudo to the corresponding DP MC opcode.
static unsigned getDpOpcode(unsigned Opc) {
  switch (Opc) {
  case W65816::LDAfi: return W65816::LDA_DP;
  case W65816::STAfi: return W65816::STA_DP;
  case W65816::CMPfi: return W65816::CMP_DP;
  case W65816::ADCfi: return W65816::ADC_DP;
  case W65816::SBCfi: return W65816::SBC_DP;
  case W65816::ANDfi: return W65816::AND_DP;
  case W65816::ORAfi: return W65816::ORA_DP;
  case W65816::EORfi: return W65816::EOR_DP;
  default: return 0;
  }
}


// IMG8..IMG15 sit at DP addresses 0xC0, 0xC2, ..., 0xCE.  IMG0..IMG7
// are at 0xD0..0xDE.  Returns the DP byte for IMGn.
static uint8_t dpAddrForImg(unsigned ImgIdx) {
  assert(ImgIdx < 16 && "IMG index out of range");
  if (ImgIdx < 8) return 0xD0 + 2 * ImgIdx;
  return 0xC0 + 2 * (ImgIdx - 8);
}


bool W65816PromoteFiToImg::runOnMachineFunction(MachineFunction &MF) {
  // DISABLED: pass produces verifier errors ("Using an undefined physical
  // register") on the kill-flag bookkeeping when an STAfi with `killed $a`
  // is rewritten to STA_DP — the next i16-imm ADC/ADCE sees $a as dead.
  // Also, for the FUNCTIONS where it would land (no-call, high-traffic
  // slots), measured static + dynamic savings were modest and didn't
  // justify the bookkeeping complexity.  Re-enable after:
  //   - tightening kill-flag preservation: only carry kill if the same
  //     operand will be the last user in the new MI (which depends on
  //     post-rewrite scheduling — needs careful liveness re-analysis).
  //   - paired-PHI promotion: when fi#A is a PHI-input and fi#B is the
  //     matching PHI-output, map them to the SAME IMG slot so the
  //     PHI move collapses to a no-op (where most of the dynamic win
  //     would come from).
  return false;
  if (skipFunction(MF.getFunction())) return false;
  const W65816Subtarget &STI = MF.getSubtarget<W65816Subtarget>();
  const W65816InstrInfo *TII = STI.getInstrInfo();
  MachineFrameInfo &MFI = MF.getFrameInfo();

  // 1. Walk all instructions, count FI accesses for promotable opcodes.
  DenseMap<int, unsigned> AccessCount;
  DenseMap<int, SmallVector<MachineInstr *, 8>> AccessSites;
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      int FiIdx = getFiOperandIdx(MI.getOpcode());
      if (FiIdx < 0) continue;
      const MachineOperand &MO = MI.getOperand(FiIdx);
      if (!MO.isFI()) continue;
      int FI = MO.getIndex();
      // Require: 2-byte size, fixed (not variable), offset operand == 0.
      // The offset operand sits right after the FI operand.
      if (MFI.isVariableSizedObjectIndex(FI)) continue;
      if (MFI.getObjectSize(FI) != 2) continue;
      // Fixed (negative-index) slots are arg slots — leave them alone.
      // Promotion would break LowerFormalArguments's expected layout.
      if (FI < 0) continue;
      const MachineOperand &OffMO = MI.getOperand(FiIdx + 1);
      if (!OffMO.isImm() || OffMO.getImm() != 0) continue;
      AccessCount[FI]++;
      AccessSites[FI].push_back(&MI);
    }
  }
  if (AccessCount.empty()) return false;

  // 2. Determine which IMG8..15 slots are already in use.
  BitVector UsedImg(8, false);
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical()) continue;
        Register R = MO.getReg();
        // IMG8..15 are not numerically contiguous with each other in
        // the W65816 register enum (subreg-pair regs sit between
        // IMG indices).  Spell them out explicitly.
        unsigned ImgIdx = 16;  // "not an IMG8..15"
        if      (R == W65816::IMG8)  ImgIdx = 0;
        else if (R == W65816::IMG9)  ImgIdx = 1;
        else if (R == W65816::IMG10) ImgIdx = 2;
        else if (R == W65816::IMG11) ImgIdx = 3;
        else if (R == W65816::IMG12) ImgIdx = 4;
        else if (R == W65816::IMG13) ImgIdx = 5;
        else if (R == W65816::IMG14) ImgIdx = 6;
        else if (R == W65816::IMG15) ImgIdx = 7;
        if (ImgIdx < 8) UsedImg.set(ImgIdx);
      }
    }
  }

  // 3. Sort FIs by access count (descending).
  SmallVector<int, 16> Ordered;
  for (auto &P : AccessCount) Ordered.push_back(P.first);
  std::sort(Ordered.begin(), Ordered.end(),
            [&](int A, int B) { return AccessCount[A] > AccessCount[B]; });

  // 4. Assign IMG slots greedily.  Each IMG8..15 slot used triggers
  //    a save/restore pair in W65816ImgCalleeSave (~20 cyc + ~12 B
  //    per slot per CALL into this function).  For recursive or
  //    deep-call-stack functions, that overhead dominates the per-
  //    access savings — measured: promoting 4 slots in fib(10)
  //    regressed it 38% (12617 → 17391 cyc).  Gate on a very high
  //    threshold + bail entirely if the function has any calls (the
  //    save/restore cost compounds with recursion / call frequency
  //    in ways the static access count can't capture).
  bool HasCalls = false;
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      if (MI.isCall()) { HasCalls = true; break; }
    }
    if (HasCalls) break;
  }
  const unsigned kAccessThreshold = HasCalls ? 999999u : 5u;
  DenseMap<int, unsigned> FiToImgIdx;
  unsigned NextFreeImg = 0;
  for (int FI : Ordered) {
    if (AccessCount[FI] < kAccessThreshold) break;
    while (NextFreeImg < 8 && UsedImg.test(NextFreeImg)) ++NextFreeImg;
    if (NextFreeImg >= 8) break;
    FiToImgIdx[FI] = NextFreeImg + 8;  // Map to IMG8..15
    ++NextFreeImg;
  }
  if (FiToImgIdx.empty()) return false;

  // 5. Rewrite each access.  Insert the new DP MC inst before the
  //    pseudo, then erase the pseudo.  Preserve flags and tied-def
  //    semantics via implicit operands.
  bool Changed = false;
  for (auto &P : FiToImgIdx) {
    int FI = P.first;
    unsigned ImgIdx = P.second;
    uint8_t DpAddr = dpAddrForImg(ImgIdx);
    LLVM_DEBUG(dbgs() << "Promote fi#" << FI << " -> IMG"
                      << ImgIdx << " ($" << format("%02x", DpAddr)
                      << "), " << AccessCount[FI] << " accesses\n");
    for (MachineInstr *MI : AccessSites[FI]) {
      unsigned Opc = MI->getOpcode();
      unsigned NewOpc = getDpOpcode(Opc);
      if (!NewOpc) continue;
      MachineBasicBlock *MBB = MI->getParent();
      DebugLoc DL = MI->getDebugLoc();
      MachineInstrBuilder NewMI =
          BuildMI(*MBB, MI, DL, TII->get(NewOpc)).addImm(DpAddr);
      // Carry implicit-def $a (LDA/ADC/SBC/AND/ORA/EOR all write $a)
      // and implicit-use $a (STA/CMP/ADC/SBC/AND/ORA/EOR all read $a).
      // ADCfi/SBCfi additionally use $p; their DP equivalents read $p
      // implicitly via the tablegen Defs/Uses.  But since we built the
      // new MI from TII->get(NewOpc), the implicit operands from the
      // descriptor are auto-added.  We only need to copy non-FI explicit
      // operands... which for our pseudos are register operands.  The
      // physical register defs/uses they carry must be preserved.
      for (const MachineOperand &MO : MI->operands()) {
        if (MO.isReg() && MO.getReg().isPhysical() && MO.isImplicit()) {
          // Skip — already added by descriptor.
          continue;
        }
        if (MO.isReg() && MO.getReg().isPhysical() && !MO.isImplicit()) {
          // Explicit physreg operand (e.g., the $a in STAfi $a, fi, 0).
          // Convert to implicit so the DP MC inst's descriptor matches.
          RegState Flags = MO.isDef() ? RegState::ImplicitDefine
                                       : RegState::Implicit;
          if (MO.isKill()) Flags = Flags | RegState::Kill;
          NewMI.addReg(MO.getReg(), Flags);
        }
        // FI/offset operands are skipped — replaced by the DP imm above.
        // VReg defs/uses should be gone post-RA; if any survived, skip.
      }
      MI->eraseFromParent();
      Changed = true;
    }
    // Mark the FI as dead so PEI can skip allocating stack for it.
    // MFI doesn't expose RemoveStackObject publicly, but setting size
    // to 0 also works in most code paths.  Actually leave it alive —
    // a 2-byte unused slot is cheap, and removing exposes us to
    // PEI bugs.
  }
  return Changed;
}
