//===-- W65816TargetMachine.cpp - Define TargetMachine for W65816 ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Top-level implementation for the W65816 target.
//
//===----------------------------------------------------------------------===//

#include <cstdlib>
#include "W65816TargetMachine.h"
#include "W65816.h"
#include "W65816MachineFunctionInfo.h"
#include "W65816TargetTransformInfo.h"
#include "TargetInfo/W65816TargetInfo.h"
#include "llvm/CodeGen/MachineCSE.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Compiler.h"
#include <optional>

using namespace llvm;

// Data layout for the 65816 lives in Triple::computeDataLayout via
// patches/0005-target-data-layout-w65816.patch.  The string is:
//   e       - little endian
//   m:e     - ELF-style symbol mangling
//   p:32:16 - 32-bit pointers (lo16 + hi-bank), 16-bit alignment
//   i16:16  - 16-bit integers aligned to 16 bits
//   i32:16  - 32-bit integers aligned to 16 bits
//   a:8     - alloca defaults to 1-byte alignment
//   n8:16   - native integer widths
//   S8      - 1-byte natural stack alignment.  JSL's 3-byte ret-addr
//             push means SP is never reliably 2-aligned inside a
//             callee; the older S16 caused SDAG to fold &buf[1] to
//             buf | 1, which breaks for odd-aligned stack locals.

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeW65816Target() {
  RegisterTargetMachine<W65816TargetMachine> X(getTheW65816Target());
  PassRegistry &PR = *PassRegistry::getPassRegistry();
  initializeW65816AsmPrinterPass(PR);
  initializeW65816DAGToDAGISelLegacyPass(PR);
  initializeW65816StackSlotCleanupPass(PR);
  initializeW65816SepRepCleanupPass(PR);
  initializeW65816FarPtrStageReusePass(PR);
  initializeW65816BranchCleanupPass(PR);
  initializeW65816TiedDefSpillPass(PR);
  initializeW65816ABridgeViaXPass(PR);
  initializeW65816UnLSRPass(PR);
  initializeW65816ShortIndexPass(PR);
  initializeW65816CarryPointerPass(PR);
  initializeW65816CounterFoldPass(PR);
  initializeW65816IndexSignPass(PR);
  initializeW65816WidenAcc16Pass(PR);
  initializeW65816SpillToXPass(PR);
  initializeW65816NegYIndYPass(PR);
  initializeW65816SjLjFinalizePass(PR);
  initializeW65816LowerWide32Pass(PR);
  initializeW65816CmpSinkPass(PR);
  initializeW65816SinkLoopIncPass(PR);
  initializeW65816DeadCyclesPass(PR);
  initializeW65816I32IncFoldPass(PR);
  initializeW65816ImgCalleeSavePass(PR);
  initializeW65816NarrowI32MulPass(PR);
  initializeW65816AlignAllocasPass(PR);
  initializeW65816CmpPreparePass(PR);
  initializeW65816SplitLoopExitsPass(PR);
  initializeW65816PromoteFiToImgPass(PR);
  initializeW65816StackSlotMergePass(PR);
  initializeW65816StackRelToImgPass(PR);
  initializeW65816Layer2StampPass(PR);
  initializeW65816Layer2GatePass(PR);

  // Default IndVarSimplify's exit-value rewriter to "never".  The
  // closed-form replacement frequently widens an i16 induction var
  // expression to i64 to avoid overflow proofs, then lowers the
  // multiply to __muldi3.  On a 16-bit target the libcall costs
  // dramatically more than the natural loop it replaces — sumOfSquares
  // shrinks from 335B (with __muldi3) to 128B (with __mulsi3 in the
  // loop) just by suppressing this rewrite, with no other benchmark
  // affected.  We do this by name through the cl::opt registry so
  // it doesn't require patching upstream llvm-mos.
  auto &Opts = cl::getRegisteredOptions();
  if (auto *Opt = Opts.lookup("replexitval")) {
    Opt->addOccurrence(0, "replexitval", "never");
  }

  // Default inline-threshold down from 225 to 50.  The LLVM default
  // is tuned for desktop CPUs where call overhead is high relative
  // to inlined-body byte cost.  On W65816 a `jsl long:foo` is just
  // 4 bytes / ~8 cycles, but each inlined ptr32 deref expands to
  // multiple instructions even with Layer 2's stack-rel-indirect-Y.
  // The tradeoff inverts: aggressive inlining bloats code without
  // commensurate cycle wins.
  //
  // History of this choice:
  // - 225 (LLVM stock): bloats heavily — Lua's lapi.c 2.45x Calypsi
  //   because index2adr (41 callers) gets copied into every API entry.
  // - 75: Lua 0.94x Calypsi total, CoreMark 0.87x — major win.
  // - 50 (current): captures CoreMark matrix.o's helper-inlining
  //   regression (1.37x -> 0.97x at threshold=50) without changing
  //   the cycle-benchmark numbers.  Lua shrinks another 2.5%.
  // - 25: further size win (-1.7% on Lua) but pushes near the floor
  //   where the inliner stops doing anything useful.
  //
  // The user can still override with `-mllvm -inline-threshold=N`.
  // See memory: feedback_lapi_inline_threshold.md +
  // feedback_coremark_matrix_test_regression.md.
  if (auto *Opt = Opts.lookup("inline-threshold")) {
    Opt->addOccurrence(0, "inline-threshold", "50");
  }

  // SimplifyCFG's if-conversion nearly off.  It computes both sides of a
  // small branch, or the second half of `a || b`, up front, because
  // elsewhere a mispredicted branch costs more than a few operations.  Here
  // a branch is 2 or 3 cycles and never mispredicted, while one 32-bit load
  // from memory and its spill are 20: `p == g[0] || p == g[1] || ...`
  // loaded every g[i] before the first compare, and the selects came back
  // as branches anyway.  A large C program ported to the IIGS runs 2.7%
  // fewer cycles.  One operation is still folded into a select: with none,
  // greedy runs out of registers in more functions, for 0.08% of the cycles.
  // `-mllvm -bonus-inst-threshold=N` and the others still override.
  for (auto [Name, Value] :
       {std::pair("bonus-inst-threshold", "0"),
        std::pair("phi-node-folding-threshold", "1"),
        std::pair("two-entry-phi-node-folding-threshold", "1")})
    if (auto *Opt = Opts.lookup(Name))
      Opt->addOccurrence(0, Name, Value);
}

static Reloc::Model getEffectiveRelocModel(std::optional<Reloc::Model> RM) {
  return RM.value_or(Reloc::Static);
}

W65816TargetMachine::W65816TargetMachine(const Target &T, const Triple &TT,
                                         StringRef CPU, StringRef FS,
                                         const TargetOptions &Options,
                                         std::optional<Reloc::Model> RM,
                                         std::optional<CodeModel::Model> CM,
                                         CodeGenOptLevel OL, bool JIT)
    : CodeGenTargetMachineImpl(T, TT.computeDataLayout(), TT, CPU, FS, Options,
                               getEffectiveRelocModel(RM),
                               getEffectiveCodeModel(CM, CodeModel::Small), OL),
      TLOF(std::make_unique<TargetLoweringObjectFileELF>()),
      Subtarget(TT, std::string(CPU), std::string(FS), *this) {
  initAsmInfo();
}

W65816TargetMachine::~W65816TargetMachine() = default;

namespace {

/// W65816 Code Generator Pass Configuration Options.
class W65816PassConfig : public TargetPassConfig {
public:
  W65816PassConfig(W65816TargetMachine &TM, PassManagerBase &PM)
      : TargetPassConfig(TM, PM) {}

  W65816TargetMachine &getW65816TargetMachine() const {
    return getTM<W65816TargetMachine>();
  }

  bool addInstSelector() override;
  void addIRPasses() override;
  void addPreRegAlloc() override;
  void addPostRegAlloc() override;
  void addPreEmitPass() override;
  void addMachineSSAOptimization() override;
  void addISelPrepare() override;

  // Greedy at -O1+; fast at -O0/optnone.  Greedy used to abort with
  // "Def isn't really dead" inside LiveRangeEdit::eliminateDeadDef
  // when InlineSpiller converted a redundant STAfi (Defs = [A]) into
  // a KILL pseudo while only marking explicit defs dead — leaving the
  // implicit-def $a live, then later trying to delete it.  Patched in
  // tools/llvm-mos/llvm/lib/CodeGen/InlineSpiller.cpp to mark all defs
  // (explicit + implicit) dead.  Bench wins after the switch:
  // popcount −19.4%, strcpy −18.9%, memcmp −8.6%, bsearch −9.2%,
  // fib(10) −2.6%.
  //
  // At -O0 / optnone (Optimized=false) we use FAST: greedy at -O0
  // left spurious COPY pseudos that lowered to STA dp / LDA dp pairs
  // around modify-in-place ops (e.g. INA), miscompiling a + 1.
  FunctionPass *createTargetRegisterAllocator(bool Optimized) override {
    return Optimized ? createGreedyRegisterAllocator()
                     : createFastRegisterAllocator();
  }
};

} // namespace

TargetPassConfig *W65816TargetMachine::createPassConfig(PassManagerBase &PM) {
  return new W65816PassConfig(*this, PM);
}

void W65816PassConfig::addIRPasses() {
  // Stamp every Function with the per-TU "w65816-layer2" attribute
  // BEFORE any IR optimization runs.  We need the stamp to be present
  // on the bitcode that gets written out for LTO, and the attribute
  // must survive all subsequent IR transforms (inliner, GVN, etc.)
  // -- function attributes are first-class IR and are preserved by
  // default.  See W65816Layer2Gate.cpp for the per-TU stamp + the
  // post-link consistency gate.  Phase 1.12 of GAP_CLOSURE_PLAN.md.
  addPass(createW65816Layer2Stamp());
  // Around LSR, which TargetPassConfig::addIRPasses() starts with: 16-bit
  // offsets for global arrays, instead of far pointers.
  if (getOptLevel() != CodeGenOptLevel::None) {
    addPass(createW65816ShortIndex(/*Reveal=*/false));
    addPass(createW65816CarryPointer());
  }
  TargetPassConfig::addIRPasses();
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816ShortIndex(/*Reveal=*/true));
  // After LSR: undo LSR's pointer-walking transform for global-array
  // loops, where the W65816's `lda <global>, X` indexed addressing is
  // cheaper than the 24-bit `[dp],Y` deref LSR produces.  Doesn't
  // affect pointer-arg loops (where LSR's transform is genuinely
  // faster) — the pass only matches `phi ptr [GlobalAddress, ...]`.
  addPass(createW65816UnLSR());
  // The counters are final now: drop those kept only to end their loop.
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816CounterFold());
}

void W65816PassConfig::addISelPrepare() {
  // SjLjEHPrepare ran in addPassesToHandleExceptions just before this;
  // our finalize pass inserts an actual setjmp at function entry +
  // a switch-on-call_site dispatch block, and erases the eh.sjlj.*
  // intrinsics our backend doesn't natively lower.  Must run BEFORE
  // the base ISelPrepare passes so isel sees the cleaned IR.
  addPass(createW65816SjLjFinalize());
  // Locals with more than natural alignment (`_Alignas(16)`).
  addPass(createW65816AlignAllocas());
  // IR-level peephole: narrow `mul i32 X, Y` to a __umulhisi3 call
  // when IR-level computeKnownBits proves the top 16 bits of both
  // operands are zero.  Catches the sumSquares-style `(u32)i * i`
  // pattern that SDAG-level analysis can't see across BB boundaries.
  addPass(createW65816NarrowI32Mul());
  // Compare shaping (post-increment loop tests, i32 == / != as a branch
  // pair).  After CodeGenPrepare so nothing re-merges the compares, and
  // only when optimizing: -O0 keeps the straight lowering.
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816CmpPrepare());
  // Loop-exit edges get their own blocks, for the PHI copies on them.
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816SplitLoopExits());
  // Global-array indexes of 16 bits, for `lda global,x`: last, as it puts
  // what selection must see in the block that uses it.
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816IndexSign());
  TargetPassConfig::addISelPrepare();
}

void W65816PassConfig::addMachineSSAOptimization() {
  // MachineCSE used to be disabled here because it incorrectly
  // eliminated "redundant" CMP instructions: P was considered
  // "available" but on this target P is clobbered by every
  // intervening LDA/STA/ADC.  The principled fix is to model
  // Uses=[P] on Bxx (so MachineCSE sees the dep) and let the
  // pass run normally — that landed in W65816InstrInfo.td.
  TargetPassConfig::addMachineSSAOptimization();

  // MachineBlockPlacement is now re-enabled.  Previously disabled
  // because W65816InstrInfo::analyzeBranch returned unanalyzable
  // unconditionally; we now decode the BRA / BRL / JMP_Abs uncond
  // direct-branch case (see W65816InstrInfo::analyzeBranch) which is
  // enough to satisfy MBP's fall-through assertion.  Conditional
  // branches stay opaque on purpose: their condition is encoded in
  // the OPCODE and the P-flag input must stay adjacent to a preceding
  // CMP, which BranchFolder doesn't know to preserve.
}

void W65816PassConfig::addPreRegAlloc() {
  // Decompose Wide32 vregs (i32 register pairs) into pairs of i16 vregs
  // BEFORE the other Acc16-targeting pre-RA passes run.  Each later
  // pass walks Acc16/Idx16/Img16 vregs; running this first means they
  // see the decomposed halves uniformly.
  addPass(createW65816LowerWide32());
  // Halves of counters that only they themselves read.
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816DeadCycles());
  // Loop-carried increments below the old value's last use, before PHI
  // elimination and the coalescer see them (see W65816SinkLoopInc.cpp).
  if (getOptLevel() != CodeGenOptLevel::None)
    addPass(createW65816SinkLoopInc());
  // Keep each compare next to its conditional branch once PHI elimination
  // has put the back-edge copies between them (see W65816CmpSink.cpp).
  if (getOptLevel() != CodeGenOptLevel::None)
    insertPass(&RegisterCoalescerID, &W65816CmpSinkID);
  addPass(createW65816ABridgeViaX());
  addPass(createW65816TiedDefSpill());
  addPass(createW65816WidenAcc16());
  // Note: there is intentionally no cross-call Acc16 pre-spill pass here.
  // An earlier W65816PreSpillCrossCall pass tried to relieve greedy's
  // single-accumulator pressure by pre-spilling cross-call vregs, but it
  // was never enabled (it bloated frames) and, as of 2026-06-30, the
  // "ran out of registers" deadlock it targeted no longer reproduces on
  // any TU in the lua + coremark + runtime corpus (the i32 / SepRep /
  // regalloc codegen fixes resolved it).  Measured cost of enabling it
  // was +0.17% .text for zero deadlocks fixed, so the pass was removed.
  // The rare residual greedy failure (if any ever returns) is handled by
  // scripts/ccRegallocFallback.sh, which retries the one affected TU with
  // -regalloc=basic.
}

void W65816PassConfig::addPostRegAlloc() {
  // FI→IMG promotion runs FIRST.  It scans for high-traffic i16
  // FrameIndex slots (LDAfi/STAfi/ADCfi/etc.) and rewrites them to
  // STA_DP/LDA_DP/ADC_DP/... pointed at free IMG8..IMG15 DP slots.
  // The introduced IMG8..15 references are then picked up by
  // ImgCalleeSave to get prologue save + epilogue restore.  See
  // W65816PromoteFiToImg.cpp.
  addPass(createW65816PromoteFiToImg());
  // ImgCalleeSave detects IMG8..IMG15 usage post-regalloc and inserts
  // prologue save + epilogue restore so those slots act as callee-
  // saved at the asm level.  Fixes picol's `expr 1+2 == 4` bug:
  // high-pressure recursive double fns use IMG8..IMG15 as scratch but,
  // without this pass, expected them preserved across calls — and
  // callees were happy to clobber them.  See W65816ImgCalleeSave.cpp.
  addPass(createW65816ImgCalleeSave());
  // SpillToX converts STA/LDA pairs to TAX/TXA bridges; StackSlotCleanup
  // then deletes still-adjacent redundant spills.  A second SpillToX
  // invocation collapses any TAX/TXA pair left adjacent by cleanup
  // (e.g. when an inner copy between bridge endpoints went away), and
  // bridges the pairs in spill slots that stack-slot coloring shares
  // between values, once cleanup has deleted the pairs it can.
  // Diagnostic lever: W65816_DISABLE_STACKOPT=1 turns off the stack-slot
  // rewriting passes (SpillToX / StackSlotCleanup / StackSlotMerge /
  // StackRelToImg) wholesale.  Used to bisect wrong-VALUES corruption in
  // large inlined frames down to this pass family without per-pass
  // rebuilds; costs size/speed, never correctness.
  if (!getenv("W65816_DISABLE_STACKOPT")) {
    addPass(createW65816SpillToX());
    addPass(createW65816StackSlotCleanup());
    addPass(createW65816SpillToX(/*SharedSlots=*/true));
  }
  // Disable MachineCopyPropagation: it eliminates `COPY $img = $a`
  // thinking the IMG dest is dead (no explicit physreg use of $img
  // remains after PEI expands STAfi-with-Img16-source into LDA_DP).
  // The COPY actually expands to STA_DP $D0 — a memory store to a
  // DP slot that libcalls (softDouble, softFloat) ALSO use as their
  // own arg-save scratch.  When MCP drops the COPY, the subsequent
  // LDA_DP $D0 reads stale memory.  Caught by `g = g/x` Newton loop:
  // iter-1's saved x_ml at $D0 was never actually written, so iter-2
  // read garbage.  The principled fix would mark IMG-targeted COPYs
  // as memory-side-effecting, but TII doesn't expose that hook;
  // disabling MCP loses some optimization but is safe.
  disablePass(&llvm::MachineCopyPropagationID);
}

void W65816PassConfig::addPreEmitPass() {
  // SpillToX one more time: now that postrapseudos has expanded
  // physreg-COPY pseudos into the real TAX/TXA opcodes, adjacent
  // TXA;TAX pairs (which the earlier SpillToX invocations couldn't
  // see in COPY form) become collapsable.
  if (!getenv("W65816_DISABLE_STACKOPT")) {
    addPass(createW65816SpillToX());
  }
  // Rewrite negative-Y indirect-Y stack-rel ops.  The pass internally checks
  // X-liveness and saves/restores X via DP $E0 when SpillToX has
  // a value parked there; without that check, the rewrite's TAX
  // would clobber spill-bridged values (caught by `addOff(p,i) {
  // p[i-1] += p[i]; }` returning p[i-1] + &p[i-1] instead of +b).
  // W65816NegYIndY was a workaround for the (sr,s),Y bank-wrap on
  // negative-Y indirect-stack-rel loads.  No current code emits
  // LDA_StackRelIndY / STA_StackRelIndY (pointer-deref now goes
  // through [$E0],Y indirect-long via the LDAptr / STAptr / STBptr
  // inserter, which forces the bank byte at $E2 to 0).  Pass left
  // in tree but disabled — re-enable if a new code path starts
  // emitting (sr,s),Y again.
  // addPass(createW65816NegYIndY());
  // Detect i32 += 1 patterns (LDA/ADC #1/STA/LDA/ADCE #0/STA) and
  // rewrite to a tighter LDA/INA/STA + INC_HI_IF_CARRY form that
  // skips the hi half on the no-carry path.  Before
  // SepRepCleanup (which has the existing ADC #±1 → INA peephole)
  // because we deliberately KEEP ADCi16imm 1 so this pass can match
  // it; the subsequent SepRepCleanup will see only the residual
  // (non-fold-eligible) ADCi16imm cases.
  // Merge the stack releases on a path into a return (call cleanup plus
  // epilogue) into one.
  addPass(createW65816ReturnPopMerge());
  addPass(createW65816I32IncFold());
  // Branch lengths are the assembler's (W65816AsmBackend relaxes a branch
  // only when its final displacement needs it), so every later pass may
  // move code freely.
  addPass(createW65816BranchCleanup());
  addPass(createW65816SepRepCleanup());
  // Merge value-equivalent stack slots last.  Runs AFTER SepRepCleanup's
  // PHI-copy hoist so the LDA-X ; STA-Y pair has been pulled out of
  // any PHP/PLP wrap — that way the stack-rel offsets on both ops are
  // the unbumped values and offset-based slot matching is stable.
  // Saves 2 inst per PHI-copy occurrence (the memory copy round-trip
  // collapses when X and Y are renamed to the same slot).  See
  // W65816StackSlotMerge.cpp.
  if (!getenv("W65816_DISABLE_STACKOPT") && !getenv("W65816_DISABLE_SLOTMERGE")) {
    addPass(createW65816StackSlotMerge());
  }
  if (!getenv("W65816_DISABLE_STACKOPT")) {
    addPass(createW65816StackRelToImg());
  }
  // Steps other than +/- 1, once every half has its final place.
  addPass(createW65816I32IncFold(/*Late=*/true));
  // Last: only now is every instruction concrete (far frames decided,
  // stack slots promoted), so the far-pointer staging into $E0..$E3 can be
  // tracked across the whole function.
  addPass(createW65816FarPtrStageReuse());
  // A load whose only use is a commutative op with the word A was just
  // stored to: fold it into the op.
  addPass(createW65816CommuteReload());
  // The folds leave the word's store unread.
  addPass(createW65816FarPtrStageReuse());
}

MachineFunctionInfo *W65816TargetMachine::createMachineFunctionInfo(
    BumpPtrAllocator &Allocator, const Function &F,
    const TargetSubtargetInfo *STI) const {
  return W65816MachineFunctionInfo::create<W65816MachineFunctionInfo>(Allocator,
                                                                      F, STI);
}

bool W65816PassConfig::addInstSelector() {
  addPass(createW65816ISelDag(getW65816TargetMachine(), getOptLevel()));
  return false;
}

void W65816TargetMachine::registerPassBuilderCallbacks(PassBuilder &PB) {
  // Hand control to W65816Layer2Gate.cpp which knows the details of
  // when / where in the optimization pipeline the Layer 2 stamp + gate
  // passes need to fire.  Phase 1.12 of GAP_CLOSURE_PLAN.md.
  registerW65816Layer2GatePasses(PB);
}


// Phase 5.2 of GAP_CLOSURE_PLAN.md: hand the inliner / cost-driven
// transforms a W65816-aware cost model so soft-float and i32 ops are
// not mis-priced as 1-cycle native ops.  See W65816TargetTransformInfo.h
// for the multipliers + history of the previous Phase 1.4c revert.
TargetTransformInfo
W65816TargetMachine::getTargetTransformInfo(const Function &F) const {
  return TargetTransformInfo(std::make_unique<W65816TTIImpl>(this, F));
}
