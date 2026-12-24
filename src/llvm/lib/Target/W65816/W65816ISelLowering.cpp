//===-- W65816ISelLowering.cpp - W65816 DAG Lowering Implementation -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// DAG lowering for the W65816: argument passing and returns over the
// A/X/Y/DPF0 register ABI (i8/i16 in A, i32 in A:X, i64 across A:X:Y + a DP
// slot, larger aggregates via sret), direct and indirect calls (the latter
// through the __jsl_indir trampoline), i32 arithmetic over the Wide32 reg
// class, custom BR_CC / SELECT_CC / SETCC including the i32 high/low split,
// and the pointer-deref load/store lowerings.
//
//===----------------------------------------------------------------------===//

#include "W65816ISelLowering.h"
#include "W65816InstrInfo.h"
#include "W65816MachineFunctionInfo.h"
#include "W65816SelectionDAGInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-lower"

// Emit a clean, source-located "unsupported" diagnostic instead of an
// internal abort for ABI cases we can't represent (types wider than the
// 4-register return ABI, value types the calling convention never sees a
// legalized form of, condition codes normalizeCC can't map).  These paths
// are unreachable from valid C today — the type legalizer and soft-float
// lowering normalize every user type into the i8/i16/i32 halves the ABI
// handles, and large aggregates go via sret — but a future frontend or an
// exotic input should get a proper `error:` with the function's location,
// never an LLVM-internal stack trace.  Callers emit the diagnostic and then
// return a safe placeholder so the rest of the function finishes building;
// codegen still fails overall because the diagnostic is an error.
static void reportUnsupported(SelectionDAG &DAG, const SDLoc &DL,
                              const Twine &Msg) {
  MachineFunction &MF = DAG.getMachineFunction();
  DAG.getContext()->diagnose(
      DiagnosticInfoUnsupported(MF.getFunction(), Msg, DL.getDebugLoc()));
}

// Loader-compat workaround: when set, LDAptr/STAptr/STBptr inserters
// load the bank byte from DP $BE (initialized by crt0 to PHK / current
// PBR) instead of forcing it to 0 via STZ $E2.  This makes pointer
// derefs land in the user's bank — matching where DBR-relative
// absolute stores go — so library functions like gmtime that store
// into static buffers via DBR-relative paths are visible to caller-
// side pointer-deref reads.  Costs 2 extra bytes / 4 cycles per ptr-
// deref (LDA dp + STA dp vs STZ dp).  Default off to keep
// size-sensitive builds (toolbox) under the $C000 IO-window ceiling.
static cl::opt<bool> LoaderBankDeref(
    "w65816-loader-bank-deref",
    cl::desc("LDAptr/STAptr inserters read bank from DP $BE (set by "
             "crt0 to PHK) instead of STZ $E2.  Required for GS/OS "
             "Loader compatibility; default off for size-sensitive "
             "builds."),
    cl::init(false), cl::Hidden);

// Layer 2 ptr32 opt: when set, ptr32 derefs assume the pointer's bank
// byte matches DBR.  Uses `lda (d,s),Y` (opcode 0xB3, stack-relative
// indirect indexed-Y) instead of staging at $E0/$E2 and using
// `lda [dp],Y` (24-bit indirect-long).  Saves ~4 instructions per
// deref.  Correct only for code that touches memory inside DBR's bank
// — malloc'd Lua state + globals + BSS qualify; cross-bank pointers
// (rare) do not.  Caller's responsibility.  Tested by hand on lapi.c.
//
// NOTE: not static -- W65816Layer2Gate.cpp reads this to stamp the
// "w65816-layer2" function attribute on every function compiled with
// Layer 2 on, so the LTO-time gate can detect mismatched TUs.  Phase
// 1.12 of GAP_CLOSURE_PLAN.md.
cl::opt<bool> DbrSafePtrs(
    "w65816-dbr-safe-ptrs",
    cl::desc("ptr32 derefs use 16-bit stack-rel-indirect-Y, assuming "
             "the pointer's bank byte matches DBR.  Significantly "
             "shrinks struct-field-heavy code (Lua's lapi.c: ~3.4× → "
             "much smaller) at the cost of safety for cross-bank "
             "pointers (which become a miscompile)."),
    cl::init(false), cl::Hidden);

W65816TargetLowering::W65816TargetLowering(const TargetMachine &TM,
                                           const W65816Subtarget &STI)
    : TargetLowering(TM, STI) {
  // Register classes for the two scalar modes.  The register allocator sees
  // A, X and Y as both 8-bit and 16-bit; a later REP/SEP pass is responsible
  // for ensuring the dynamic mode matches the selected class.
  addRegisterClass(MVT::i8,  &W65816::Acc8RegClass);
  addRegisterClass(MVT::i16, &W65816::Acc16RegClass);
  addRegisterClass(MVT::i32, &W65816::Wide32RegClass);

  computeRegisterProperties(STI.getRegisterInfo());

  setStackPointerRegisterToSaveRestore(W65816::SP);
  setBooleanContents(ZeroOrOneBooleanContent);
  setBooleanVectorContents(ZeroOrOneBooleanContent);

  // GlobalAddress and ExternalSymbol: lower to W65816ISD::Wrapper so a
  // tablegen pattern can fold them into instruction operands.
  setOperationAction(ISD::GlobalAddress,  MVT::i16, Custom);
  setOperationAction(ISD::ExternalSymbol, MVT::i16, Custom);
  setOperationAction(ISD::GlobalAddress,  MVT::i32, Custom);
  setOperationAction(ISD::ExternalSymbol, MVT::i32, Custom);
  setOperationAction(ISD::BlockAddress,   MVT::i16, Custom);
  setOperationAction(ISD::BlockAddress,   MVT::i32, Custom);
  // FrameIndex i32 has its own DAG-to-DAG path in W65816ISelDAGToDAG.cpp.

  // BR_CC is custom-lowered to a CMP + W65816ISD::BR_CC chain so we can
  // emit the right BEQ/BNE/BCS/BCC mnemonic per condition.
  setOperationAction(ISD::BR_CC,    MVT::i16, Custom);
  setOperationAction(ISD::BR_CC,    MVT::i8,  Custom);
  setOperationAction(ISD::BRCOND,   MVT::Other, Expand);
  setOperationAction(ISD::BR_JT,    MVT::Other, Expand);
  // BRIND (computed-goto `goto *p`, indirectbr IR) has no direct
  // 65816 instruction — JMP (abs) / JMP [abs] read the target pointer
  // from MEMORY, not a register.  Custom-lower to: store the pointer's
  // 16-bit low half (offset within the program's PBR-pinned code bank)
  // to $00B8 (the __indirTarget DP slot already reserved for indirect
  // calls — see libgcc.s), then emit a `JMP ($00B8)` via the BRIND
  // pseudo.  Single-bank assumption on the target's code: same as
  // every other JMP/BRA in our codegen.
  //
  // The ptr is i32 under p:32:16 (current default) — extract sub_lo.
  // Under p:16 (legacy ptr16), it's already i16.
  setOperationAction(ISD::BRIND, MVT::Other, Custom);

  // SETCC and SELECT_CC: custom-lowered to a CMP + W65816ISD::SELECT_CC
  // pseudo (with usesCustomInserter=1) that EmitInstrWithCustomInserter
  // expands into a Bxx + diamond CFG + PHI.  SETCC funnels through the
  // same path with TVal=1 / FVal=0.  SELECT (no condition operand) is
  // expanded to SELECT_CC by the legalizer using SETNE against zero.
  setOperationAction(ISD::SETCC,     MVT::i16, Custom);
  setOperationAction(ISD::SETCC,     MVT::i8,  Custom);
  setOperationAction(ISD::SELECT_CC, MVT::i16, Custom);
  setOperationAction(ISD::SELECT_CC, MVT::i8,  Custom);
  setOperationAction(ISD::SELECT,    MVT::i16, Expand);
  setOperationAction(ISD::SELECT,    MVT::i8,  Expand);
  // 65816 has no inline sign-extend instruction; synthesize i8 -> i16
  // via a bit-7 test and SELECT_CC (see LowerSignExtend).
  setOperationAction(ISD::SIGN_EXTEND, MVT::i16, Custom);

  // BSWAP: no native byte-swap instruction (XBA swaps the two halves
  // of the 16-bit accumulator only when in 8-bit M mode, hard to
  // exploit cleanly).  Lower to shifts + ORs via the generic Expand
  // path — SDAG turns `bswap(i32)` into four byte extracts ORed back
  // together, which our existing patterns handle.  Required for
  // portable C that constructs a big-endian word from byte loads:
  // `((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | b[3]`
  // (SHA-256 message-schedule, JPEG/PNG headers, etc.).
  setOperationAction(ISD::BSWAP, MVT::i16, Expand);
  setOperationAction(ISD::BSWAP, MVT::i32, Expand);
  setOperationAction(ISD::BSWAP, MVT::i64, Expand);

  // We have zextload-i8 and extload-i8 patterns (LDA + AND #$FF / bare
  // LDA for the anyext case).  No native sextload; mark it Expand so
  // LLVM rewrites `sextload i16, i8` into `(sign_extend (load i8))`,
  // which then flows through LowerSignExtend's branchless 3-insn
  // sequence (AND #$00FF; EOR #$0080; SEC; SBC #$0080).
  for (MVT VT : MVT::integer_valuetypes())
    setLoadExtAction(ISD::SEXTLOAD, VT, MVT::i8, Expand);

  // GlobalOpt sometimes narrows a `short` global to `i1` when it sees
  // every assignment is 0 or 1.  Custom-lower so LowerLoad rewrites
  // `zext/sext/anyext from i1` into a plain byte load + appropriate
  // mask.  Both i16 and i8 result widths can appear, depending on
  // whether the consumer wants the value as `short` or `bool`.  Also
  // i32 result widths under ptr32: an `if (!g)` guard against a
  // narrowed-to-i1 global feeds an i32 comparison, so the legalizer
  // requests ZEXTLOAD/SEXTLOAD/EXTLOAD i32 ← i1.  Without Custom action
  // for the i32 result the legalizer leaves the load alone, isel has
  // no matching pattern, and we get a "Cannot select" fatal at -O2.
  for (MVT ResVT : {MVT::i8, MVT::i16, MVT::i32}) {
    setLoadExtAction(ISD::ZEXTLOAD, ResVT, MVT::i1, Custom);
    setLoadExtAction(ISD::SEXTLOAD, ResVT, MVT::i1, Custom);
    setLoadExtAction(ISD::EXTLOAD,  ResVT, MVT::i1, Custom);
  }

  // Only register i32 ext-load / trunc-store and Custom actions when
  // i32 is actually a legal type (ptr32 mode active).  Otherwise the
  // Custom-action calls intercept i16/i8 ops, and LowerTruncate's
  // SDValue()-on-non-i32 bail breaks the i16→i8 trunc pattern (same
  // root cause as the earlier LOAD-Custom-breaks-LDAptr issue).
  bool ptr32Active = isTypeLegal(MVT::i32);
  if (ptr32Active) {
    for (MVT MemVT : {MVT::i8, MVT::i16}) {
      setLoadExtAction(ISD::ZEXTLOAD, MVT::i32, MemVT, Expand);
      setLoadExtAction(ISD::SEXTLOAD, MVT::i32, MemVT, Expand);
      setLoadExtAction(ISD::EXTLOAD,  MVT::i32, MemVT, Expand);
      setTruncStoreAction(MVT::i32, MemVT, Expand);
    }
    // Truncating byte stores (`s->c = (char)v`) land as TRUNCSTORE
    // i16->i8 in SDAG after combiner canonicalization.  Custom-route
    // through LowerStore so the ptr-offset peel fires for them too.
    setTruncStoreAction(MVT::i16, MVT::i8, Custom);
  }

  // Vararg support: VASTART writes the address of the first vararg slot
  // to the va_list pointer.  VAARG/VACOPY/VAEND use the default
  // expansions that load through that pointer and bump it.  This makes
  // <stdarg.h>-style functions (e.g. printf-likes) compile cleanly.
  setOperationAction(ISD::VASTART, MVT::Other, Custom);
  // Custom VAARG so we DON'T align the va_list pointer.  The default
  // expansion rounds up to the type's preferred alignment (S16 = 2),
  // but caller-pushed args land at PHA's resulting odd S+1 address.
  // Aligning would skip the low byte and read garbage.
  setOperationAction(ISD::VAARG,   MVT::Other, Custom);
  setOperationAction(ISD::VACOPY,  MVT::Other, Expand);
  setOperationAction(ISD::VAEND,   MVT::Other, Expand);

  // C++ exceptions (SJLJ model) — clang lowers exception machinery into
  // these intrinsics via SjLjEHPrepare.  We don't have native handling
  // for any of them on this target; mark Expand so LegalizeDAG falls
  // back to its no-op stubs (setjmp returns 0, longjmp is a no-op,
  // setup_dispatch is a chain pass-through).  The actual EH semantics
  // are provided at runtime by libcxxabi (__cxa_throw etc.) calling
  // _Unwind_SjLj_RaiseException, which in turn longjmps via the
  // function context the prologue prepared.  See
  // runtime/src/libcxxabiSjlj.c for the runtime side.
  setOperationAction(ISD::EH_SJLJ_SETJMP,         MVT::i32,   Expand);
  setOperationAction(ISD::EH_SJLJ_SETJMP,         MVT::i16,   Expand);
  setOperationAction(ISD::EH_SJLJ_LONGJMP,        MVT::Other, Expand);
  setOperationAction(ISD::EH_SJLJ_SETUP_DISPATCH, MVT::Other, Custom);
  // SJLJ exception lowering uses FRAMEADDR(0) to read the current frame
  // pointer.  We don't reserve a frame pointer in general; return the
  // entry-SP-equivalent value (current SP read via TSC) — good enough
  // for SJLJ's purpose of identifying the call frame.
  setOperationAction(ISD::FRAMEADDR,              MVT::i16,   Custom);
  setOperationAction(ISD::FRAMEADDR,              MVT::i32,   Custom);
  // stacksave / stackrestore — used by SjLjEHPrepare to save/restore SP
  // around invoke calls.  The jmp_buf already captures SP via TSC in
  // our setjmp implementation, so these are redundant here.  Lower
  // stacksave to a constant 0 (the value is stored into the function
  // context but never used for restoration on our target) and
  // stackrestore to a chain pass-through (no-op).
  // SJLJ EH uses STACKSAVE/STACKRESTORE.  Default Expand calls
  // CopyFromReg/$SP which fails because SP has no register class.
  // Custom-lower to a Constant 0 (stacksave) and chain-passthrough
  // (stackrestore) — our SJLJ runtime doesn't actually use these
  // values; setjmp/longjmp manage SP directly via TSC/TCS.
  setOperationAction(ISD::STACKSAVE,    MVT::Other, Custom);
  setOperationAction(ISD::STACKRESTORE, MVT::Other, Custom);
  // FRAMEADDR is set Custom above for SJLJ; don't set it Expand here
  // (the second setOperationAction would override the first).
  setOperationAction(ISD::RETURNADDR,             MVT::i16,   Expand);
  // W65816 pointers are i32; legalizer queries the action for the pointer
  // type, so register Expand for i32 too. Without this,
  // __builtin_return_address(0) ICEs in LowerOperation (no Custom handler
  // for RETURNADDR).
  setOperationAction(ISD::RETURNADDR,             MVT::i32,   Expand);
  setOperationAction(ISD::FRAME_TO_ARGS_OFFSET,   MVT::i16,   Expand);
  setOperationAction(ISD::EH_DWARF_CFA,           MVT::i16,   Expand);

  // ISD::TRAP — __builtin_trap(), -fsanitize-trap=undefined.  Default
  // expansion is a libcall to abort(); UBSan-min wants a BRK with a
  // pickup sentinel instead so the trap site is identifiable from a
  // memory dump without a working stdio path.  Custom-lower to a
  // W65816ISD::TRAP target node; the InstrInfo.td pattern routes it
  // to BRK_pseudo, whose AsmPrinter expansion writes 0xBE to $70 and
  // then issues BRK + a self-loop (headless MAME mis-vectors BRK, so
  // the spin is what actually halts).
  setOperationAction(ISD::TRAP,                   MVT::Other, Custom);
  // DEBUGTRAP follows the same shape — same node, same expansion.
  setOperationAction(ISD::DEBUGTRAP,              MVT::Other, Custom);

  // The 65816 has no hardware multiplier or divider.  Multiply by a
  // power-of-two constant is auto-rewritten to shifts by the DAG
  // combiner; arbitrary multiply / divide / mod go through libcalls
  // (`__mulhi3` for i16 multiply etc.).  The libcall expander emits a
  // standard CALL node which flows through LowerCall, so multi-arg
  // call lowering must be working first (it is, see task #26).
  setOperationAction(ISD::MULHU,  MVT::i16, Expand);
  setOperationAction(ISD::MULHS,  MVT::i16, Expand);
  setOperationAction(ISD::SMUL_LOHI, MVT::i16, Expand);
  setOperationAction(ISD::UMUL_LOHI, MVT::i16, Expand);
  // (a constant of three signed digits is shifts and adds: LowerOperation)
  setOperationAction(ISD::MUL,    MVT::i16, Custom);

  // i8 multiply / mulh / div / rem: SDAG narrows e.g. `x / 10` to
  // `mulhu i8 x, -51` + shift when it proves operands fit in i8.
  // The 65816 has no native 8-bit multiplier; route everything
  // through the 16-bit libcalls by Promoting i8 ops to i16.
  setOperationAction(ISD::MUL,   MVT::i8, Promote);
  setOperationAction(ISD::MULHU, MVT::i8, Promote);
  setOperationAction(ISD::MULHS, MVT::i8, Promote);
  setOperationAction(ISD::SDIV,  MVT::i8, Promote);
  setOperationAction(ISD::UDIV,  MVT::i8, Promote);
  setOperationAction(ISD::SREM,  MVT::i8, Promote);
  setOperationAction(ISD::UREM,  MVT::i8, Promote);
  setOperationAction(ISD::SMUL_LOHI, MVT::i8, Expand);
  setOperationAction(ISD::UMUL_LOHI, MVT::i8, Expand);
  // CTPOP/CTLZ/CTTZ/ROTL/ROTR — no hardware support.  Expand lets the
  // type legalizer rewrite into a sequence of basic ops.  Without
  // this, e.g. `x && !(x & (x-1))` (LLVM canonicalises to popcount==1)
  // or `(x << 1) | (x >> 15)` (canonicalised to rotl) hit "Cannot
  // Select" at isel.
  for (MVT VT : {MVT::i8, MVT::i16, MVT::i32}) {
    setOperationAction(ISD::CTPOP, VT, Expand);
    setOperationAction(ISD::CTLZ,  VT, Expand);
    setOperationAction(ISD::CTTZ,  VT, Expand);
    setOperationAction(ISD::CTLZ_ZERO_UNDEF, VT, Expand);
    setOperationAction(ISD::CTTZ_ZERO_UNDEF, VT, Expand);
    setOperationAction(ISD::ROTL, VT, Expand);
    setOperationAction(ISD::ROTR, VT, Expand);
  }
  setOperationAction(ISD::SDIV,   MVT::i16, LibCall);
  setOperationAction(ISD::UDIV,   MVT::i16, LibCall);
  setOperationAction(ISD::SREM,   MVT::i16, LibCall);
  setOperationAction(ISD::UREM,   MVT::i16, LibCall);
  setOperationAction(ISD::SDIVREM, MVT::i16, Expand);
  setOperationAction(ISD::UDIVREM, MVT::i16, Expand);

  // Variable-amount and large-constant shifts.  We have inline
  // patterns for shift-by-1..4; everything else goes through
  // __ashlhi3 / __lshrhi3 / __ashrhi3.  Setting the action to Custom
  // lets us return SDValue() for the fast cases and route everything
  // else through the libcall lowering helper.
  setOperationAction(ISD::SHL, MVT::i16, Custom);
  setOperationAction(ISD::SRL, MVT::i16, Custom);
  setOperationAction(ISD::SRA, MVT::i16, Custom);
  // i8 shifts go through Custom too — LowerShift detects the i8 result
  // and routes through trunc(i16-shift(zext_or_sext(lhs), amount)).
  // Avoids needing a parallel set of qi3 libcalls.
  setOperationAction(ISD::SHL, MVT::i8, Custom);
  setOperationAction(ISD::SRL, MVT::i8, Custom);
  setOperationAction(ISD::SRA, MVT::i8, Custom);

  // LOAD / STORE Custom-lowering for ptr32 mode is intentionally NOT
  // wired here in ptr16 mode.  Setting LOAD Custom and returning
  // SDValue() from LowerLoad short-circuits the i16-result LDAptr/
  // STAptr selection paths (the Custom→empty→Legal fall-through doesn't
  // re-enter pattern matching).  When ptr32 is activated, this hook
  // needs a different gating mechanism — likely an isel-time
  // replacement triggered by addrspacecast or a target DAG combine.
  // See LowerLoad / LowerStore — currently dead code.

  // ADDC/ADDE/SUBC/SUBE are the legacy SDNodes with implicit Glue carrying
  // the carry/borrow flag between the two halves of a multi-precision add or
  // sub.  Setting them Legal triggers the type legalizer's carry-chain split
  // for i32 ADD/SUB, which lowers to native ADC/SBC pairs (~7 instructions)
  // instead of the default UADDO+SETCC+ADD-of-bool path (~25 instructions).
  // The matching tablegen pseudos add Defs/Uses on the P register, which
  // tablegen wires up to the SDNode's SDNPInGlue/SDNPOutGlue automatically.
  setOperationAction(ISD::ADDC, MVT::i16, Legal);
  setOperationAction(ISD::ADDE, MVT::i16, Legal);
  setOperationAction(ISD::SUBC, MVT::i16, Legal);
  setOperationAction(ISD::SUBE, MVT::i16, Legal);

  // i32 (long).  Type legalization splits i32 into two i16 halves; with
  // ADDC/ADDE Legal (above), ADD/SUB go through the native carry chain.
  // AND/OR/XOR split cleanly into per-half ops with no carry to track.
  // Multiply/divide/shift go through libcall stubs whose
  // implementations live in runtime/src/libgcc.s.  SHL_PARTS / SRL_PARTS
  // / SRA_PARTS are the SDNodes the type legalizer emits when splitting
  // a variable-amount shift; without an action they get "Cannot select".
  // LibCall on the parent node routes the whole shift through one
  // __ashlsi3 / __lshrsi3 / __ashrsi3 call, which is both smaller and
  // simpler than implementing a 32-bit shift in 65816 assembly inline.
  for (MVT VT : {MVT::i32}) {
    // MUL i32 is Custom-lowered: the typical fall-through libcall is
    // __mulsi3 (32x32 -> 32), but when both operands are ZEXT from i16
    // we can emit __umulhisi3 (16x16 -> 32) instead.  Saves ~60 cyc per
    // call on the `(unsigned long)i * i` pattern — see LowerMUL_I32.
    setOperationAction(ISD::MUL,  VT, Custom);
    setOperationAction(ISD::SDIV, VT, LibCall);
    setOperationAction(ISD::UDIV, VT, LibCall);
    setOperationAction(ISD::SREM, VT, LibCall);
    setOperationAction(ISD::UREM, VT, LibCall);
    setOperationAction(ISD::MULHU, VT, Expand);
    setOperationAction(ISD::MULHS, VT, Expand);
    setOperationAction(ISD::SMUL_LOHI, VT, Expand);
    setOperationAction(ISD::UMUL_LOHI, VT, Expand);
    setOperationAction(ISD::SDIVREM, VT, Expand);
    setOperationAction(ISD::UDIVREM, VT, Expand);
    // i32 shifts route through a libcall via the
    // preferredShiftLegalizationStrategy override (see header).  No
    // explicit SHL/SHL_PARTS action needed — the override forces the
    // type-legalizer's libcall path before SHL_PARTS would be emitted.
  }
  // i64 shifts — route to libcall before the type legalizer tries
  // to split via the next-legal-type (which becomes i32 in ptr32 mode
  // and triggers a SDAG combine loop on `i64 >> K` patterns).  By
  // marking SHL/SRL/SRA i64 LibCall here, the operation legalizer
  // picks up the libcall path even though i64 itself is illegal.
  for (MVT VT : {MVT::i64}) {
    setOperationAction(ISD::SHL, VT, LibCall);
    setOperationAction(ISD::SRL, VT, LibCall);
    setOperationAction(ISD::SRA, VT, LibCall);
  }

  if (ptr32Active) {
    for (unsigned Op : {ISD::ADD, ISD::SUB, ISD::AND, ISD::OR, ISD::XOR})
      setOperationAction(Op, MVT::i32, Custom);
    setOperationAction(ISD::SHL, MVT::i32, Custom);
    setOperationAction(ISD::SRL, MVT::i32, Custom);
    setOperationAction(ISD::SRA, MVT::i32, Custom);
    setOperationAction(ISD::ZERO_EXTEND, MVT::i32, Custom);
    setOperationAction(ISD::SIGN_EXTEND, MVT::i32, Custom);
    setOperationAction(ISD::ANY_EXTEND,  MVT::i32, Custom);
    // SIGN_EXTEND_INREG with i32 result and inner type i1/i8/i16:
    // the combiner emits this for `(int32_t)((int8_t)x)` and for
    // `-(crc & 1ul)` (the i1 case shows up in CRC32 loops).  No
    // tablegen pattern covers the i32 form; Custom-lower to per-half
    // ops.  IMPORTANT: LegalizeDAG looks up the action for
    // SIGN_EXTEND_INREG using the INNER VT (the operand value type),
    // not the result VT.  See LegalizeDAG.cpp:
    //   Action = TLI.getOperationAction(Op, InnerType);
    setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i1,  Custom);
    setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i8,  Custom);
    setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i16, Custom);
    setOperationAction(ISD::TRUNCATE,    MVT::i16, Custom);
    setOperationAction(ISD::TRUNCATE,    MVT::i8,  Custom);
    setOperationAction(ISD::LOAD,  MVT::i32, Custom);
    setOperationAction(ISD::STORE, MVT::i32, Custom);
    // Also Custom for i16/i8 LOAD/STORE in ptr32 mode so LowerLoad/
    // LowerStore can fold Wide32(Wrapper, WrapperBank) of the same
    // global (or a raw GlobalAddress) to a plain abs-16 access
    // (DBR-relative).  Without this, every `g` access for a
    // same-segment global goes through the 14-byte [dp],y
    // indirect-long path even though the bank is implicit in DBR.
    setOperationAction(ISD::STORE, MVT::i16, Custom);
    setOperationAction(ISD::STORE, MVT::i8,  Custom);
    setOperationAction(ISD::LOAD,  MVT::i16, Custom);
    setOperationAction(ISD::LOAD,  MVT::i8,  Custom);
    // ZEXTLOAD i16-from-i8 also Custom — the DAG combiner folds
    // (zext (load i8 @g)) into one zextload SDNode, so we need to
    // apply the same global-address fold there.  SEXTLOAD/EXTLOAD
    // already have Expand actions from earlier setLoadExtAction
    // calls; leave those alone (Custom would require parallel
    // tablegen patterns we don't have).
    setLoadExtAction(ISD::ZEXTLOAD, MVT::i16, MVT::i8, Custom);
    setOperationAction(ISD::SETCC,     MVT::i32, Custom);
    setOperationAction(ISD::BR_CC,     MVT::i32, Custom);
    setOperationAction(ISD::SELECT_CC, MVT::i32, Custom);
    setOperationAction(ISD::SELECT,    MVT::i32, Custom);
    setOperationAction(ISD::Constant,  MVT::i32, Custom);
    // An i64 compare is one CMP/SBC chain over its four words (lowerI32Cmp)
    // instead of the generic expansion's nested per-half selects.  The type
    // legalizer looks these up by the compare operands' type; a SELECT_CC
    // with an i64 result also asks ReplaceNodeResults, which declines.
    setOperationAction(ISD::SETCC,     MVT::i64, Custom);
    setOperationAction(ISD::BR_CC,     MVT::i64, Custom);
    setOperationAction(ISD::SELECT_CC, MVT::i64, Custom);
  }

  // Disable jump tables.  Generating them costs us BRIND (indirect
  // branch via 16-bit pointer load), which we don't have.  A long
  // if-else chain compiles fine without them.  Setting the threshold
  // to UINT_MAX makes LLVM never form a jump table.
  setMinimumJumpTableEntries(UINT_MAX);

  // Variable-length arrays / dynamic stack allocation.  Lowered to
  // `tsc; sec; sbc size; tcs; inc a` — A returns the address of the
  // allocated region.  Limitation: this shifts SP, so any FrameIndex
  // accessed *after* a DYNAMIC_STACKALLOC reads from a wrong offset
  // (we have no frame pointer).  Suitable for the common pattern
  // "alloca; initialise; pass; return"; complex VLA use mixed with
  // local-variable access across the alloca will miscompile.  A real
  // FP (DP slot or X-as-FP) would lift this restriction.
  setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i16, Custom);
  if (ptr32Active)
    setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i32, Custom);

  // Opt into PerformDAGCombine on LOAD nodes — needed for the
  // address-select reverse combine (see W65816TargetLowering::
  // PerformDAGCombine).
  // setTargetDAGCombine(ISD::LOAD); // bisecting pickif hang
  // SHL combine disabled while debugging the ptr32 i64-phi hang.
  // setTargetDAGCombine(ISD::SHL);

  // Combine STORE / LOAD with const-int i32 pointer to a form that
  // survives LowerI32Constant (which would otherwise split the ptr
  // into a Wide32 reg pair and lose the const-addr fast path).
  // See PerformDAGCombine.
  setTargetDAGCombine(ISD::STORE);
  setTargetDAGCombine(ISD::LOAD);
  // Float / double compares the operand's bits decide become integer
  // compares instead of soft-float libcalls (see combineFPSetCCConst).
  setTargetDAGCombine(ISD::SETCC);
}

// Map an LLVM SETCC condition to a W65816 branch.  Returns the condition
// code along with possibly-swapped LHS/RHS; some signed comparisons are
// rewritten to use unsigned ones with a tweaked operand because the
// 65816 has no native signed branch other than BMI/BPL on a value, not
// on a comparison result.
// Map an LLVM SETCC condition to a 65816 branch.  Unsigned codes use
// BCS/BCC after CMP.  Signed SETLT/SETGE map to BMI/BPL — correct only
// when the comparison cannot overflow.  For values produced by typical
// C arithmetic on i16 this is usually fine; values near INT16_MIN/MAX
// could give wrong results until we emit the BVS handling sequence.
// SETGT / SETLE are rewritten to SETLT / SETGE with constant + 1 in
// LowerBR_CC, mirroring the SETULE / SETUGT path.
static W65816CC::CondCode mapCC(ISD::CondCode CC) {
  switch (CC) {
  case ISD::SETEQ:  return W65816CC::COND_EQ;
  case ISD::SETNE:  return W65816CC::COND_NE;
  case ISD::SETUGE: return W65816CC::COND_HS;
  case ISD::SETULT: return W65816CC::COND_LO;
  case ISD::SETLT:  return W65816CC::COND_MI;
  case ISD::SETGE:  return W65816CC::COND_PL;
  default:
    return W65816CC::COND_INVALID;
  }
}

// If both compare operands are i8, widen them to i16 so the existing
// i16 CMP path can handle them.  Use ZEXT for unsigned/eq/ne CCs and
// SEXT for signed CCs — picking the wrong extension would invert the
// answer (e.g. -1i8 sext to 0xFFFF compares < 1 signed; zext to 0x00FF
// compares > 1 unsigned, which would flip a signed less-than).
static void promoteI8Cmp(SDValue &LHS, SDValue &RHS, ISD::CondCode CC,
                         SelectionDAG &DAG, const SDLoc &DL) {
  if (LHS.getValueType() != MVT::i8) return;
  unsigned Ext;
  switch (CC) {
  case ISD::SETLT: case ISD::SETLE: case ISD::SETGT: case ISD::SETGE:
    Ext = ISD::SIGN_EXTEND; break;
  default:
    Ext = ISD::ZERO_EXTEND; break;  // unsigned + eq/ne
  }
  LHS = DAG.getNode(Ext, DL, MVT::i16, LHS);
  RHS = DAG.getNode(Ext, DL, MVT::i16, RHS);
}

// LHS - RHS with bit 15 set exactly when LHS < RHS, both signed: the
// subtraction's sign, turned where it overflowed.  Its test is then the
// plain sign test, `cmp #0 ; bmi / bpl`, whose CMP StackSlotCleanup drops:
//   lda a ; sec ; sbc b ; bvc L ; eor #$8000 ; L: bmi
// 5 cycles more than an unsigned compare (4 when it overflows), where
// turning both operands' sign bits takes 6 and, b being changed, its trip
// through A into a temporary: 8 to 10 more.
static SDValue emitSignedDiff(SelectionDAG &DAG, const SDLoc &DL, SDValue LHS,
                              SDValue RHS) {
  SDValue Sub = DAG.getNode(W65816ISD::SUBV, DL,
                            DAG.getVTList(MVT::i16, MVT::Glue), LHS, RHS);
  // (Not glued to its CMP: measured slower, on a large program.)
  return DAG.getNode(W65816ISD::SIGN_FIX, DL, MVT::i16, Sub, Sub.getValue(1));
}

// Normalize a (LHS, RHS, CC) triple so the result is something we can
// emit with one CMP + Bxx.  Returns the W65816 condition code; updates
// LHS/RHS/CC in place.  Returns COND_INVALID on failure.
static W65816CC::CondCode normalizeCC(SDValue &LHS, SDValue &RHS,
                                      ISD::CondCode &CC, SelectionDAG &DAG,
                                      const SDLoc &DL) {
  // CMP wants the comparand (constant or memory) on the right.  If a DAG
  // pre-pass put the constant on the left, swap and flip the condition.
  if (isa<ConstantSDNode>(LHS) && !isa<ConstantSDNode>(RHS)) {
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
  }

  // Sign tests: x < 0 and x >= 0, and the x <= -1 / x > -1 forms instcombine
  // canonicalises some of them to.  The sign is a single bit, so no ordered
  // compare is needed: an i16 is `cmp #0 ; bmi/bpl` (StackSlotCleanup then
  // drops the cmp when the op that produced x already set N), 6 cycles less
  // than the sign-bias XOR below; an i8's sign is bit 7, so it is
  // `and #$80 ; bne/beq` instead of an 11-cycle sign extension.
  if (auto *KC = dyn_cast<ConstantSDNode>(RHS)) {
    int64_t K = KC->getSExtValue();
    bool Negative =
        (CC == ISD::SETLT && K == 0) || (CC == ISD::SETLE && K == -1);
    bool NonNegative =
        (CC == ISD::SETGE && K == 0) || (CC == ISD::SETGT && K == -1);
    EVT VT = LHS.getValueType();
    if ((Negative || NonNegative) && (VT == MVT::i16 || VT == MVT::i8)) {
      RHS = DAG.getConstant(0, DL, MVT::i16);
      if (VT == MVT::i8) {
        SDValue Wide = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i16, LHS);
        LHS = DAG.getNode(ISD::AND, DL, MVT::i16, Wide,
                          DAG.getConstant(0x80, DL, MVT::i16));
        CC = Negative ? ISD::SETNE : ISD::SETEQ;
        return Negative ? W65816CC::COND_NE : W65816CC::COND_EQ;
      }
      CC = Negative ? ISD::SETLT : ISD::SETGE;
      return Negative ? W65816CC::COND_MI : W65816CC::COND_PL;
    }
  }

  promoteI8Cmp(LHS, RHS, CC, DAG, DL);

  // Signed compare with any other constant, via "EOR with sign bit then
  // unsigned compare":
  //   a < b (signed)  iff  (a ^ 0x8000) < (b ^ 0x8000) (unsigned)
  // The XOR flips the sign bit, which converts signed-int ordering to
  // unsigned-int ordering on the same bits.  This avoids the WDC's
  // missing "BLT signed" — BMI/BPL alone read the sign of (a-b)
  // without the V-flag overflow correction, giving wrong results
  // when the subtraction overflows (e.g., INT16_MIN < 1 produced
  // false because (-32768 - 1) = +32767 has N=0).  After the EOR
  // transform we use BCC/BCS which depend on the carry from CMP and
  // don't suffer overflow corruption.
  //
  // Cost: one EOR, as the constant's folds: 2 cycles less than the
  // difference with its SEC and BVC.
  bool SignedCmp = (CC == ISD::SETLT || CC == ISD::SETLE ||
                    CC == ISD::SETGT || CC == ISD::SETGE);
  // Two numbers known to have the same sign order alike unsigned.
  if (SignedCmp && LHS.getValueType() == MVT::i16) {
    KnownBits L = DAG.computeKnownBits(LHS), R = DAG.computeKnownBits(RHS);
    if ((L.isNonNegative() && R.isNonNegative()) ||
        (L.isNegative() && R.isNegative())) {
      CC = CC == ISD::SETLT   ? ISD::SETULT
           : CC == ISD::SETLE ? ISD::SETULE
           : CC == ISD::SETGT ? ISD::SETUGT
                              : ISD::SETUGE;
      SignedCmp = false;
    }
  }
  // Against anything but a constant (whose own sign bit turns for nothing):
  // the difference's sign, x <= y as !(y < x).  Where the difference cannot
  // overflow, a CMP's N is already right.
  if (SignedCmp && LHS.getValueType() == MVT::i16 &&
      !isa<ConstantSDNode>(RHS)) {
    if (CC == ISD::SETGT || CC == ISD::SETLE) {
      std::swap(LHS, RHS);
      CC = ISD::getSetCCSwappedOperands(CC);
    }
    if (DAG.computeOverflowForSignedSub(LHS, RHS) != SelectionDAG::OFK_Never) {
      LHS = emitSignedDiff(DAG, DL, LHS, RHS);
      RHS = DAG.getConstant(0, DL, MVT::i16);
    }
    return CC == ISD::SETLT ? W65816CC::COND_MI : W65816CC::COND_PL;
  }
  // Against a constant the difference cannot overflow with: CMP's N, A kept.
  if (SignedCmp && LHS.getValueType() == MVT::i16)
    if (auto *KC = dyn_cast<ConstantSDNode>(RHS)) {
      int64_t K = KC->getSExtValue();
      bool Next = CC == ISD::SETGT || CC == ISD::SETLE;   // x <= K: x < K + 1
      SDValue KR = DAG.getConstant((K + Next) & 0xFFFF, DL, MVT::i16);
      if (!(Next && K == 0x7FFF) &&
          DAG.computeOverflowForSignedSub(LHS, KR) == SelectionDAG::OFK_Never) {
        RHS = KR;
        CC = CC == ISD::SETGT   ? ISD::SETGE
             : CC == ISD::SETLE ? ISD::SETLT
                                : CC;
        return CC == ISD::SETLT ? W65816CC::COND_MI : W65816CC::COND_PL;
      }
    }
  if (SignedCmp && LHS.getValueType() == MVT::i16) {
    EVT VT = LHS.getValueType();
    SDValue Mask = DAG.getConstant(0x8000, DL, VT);
    LHS = DAG.getNode(ISD::XOR, DL, VT, LHS, Mask);
    RHS = DAG.getNode(ISD::XOR, DL, VT, RHS, Mask);
    switch (CC) {
    case ISD::SETLT: CC = ISD::SETULT; break;
    case ISD::SETLE: CC = ISD::SETULE; break;
    case ISD::SETGT: CC = ISD::SETUGT; break;
    case ISD::SETGE: CC = ISD::SETUGE; break;
    default: break;
    }
  }

  // Rewrite SETULE / SETUGT to SETULT / SETUGE with constant +/- 1.
  // (SETLE / SETGT have already been converted to their unsigned
  // counterparts above for i16; this handles original SETULE/SETUGT
  // and the post-transform SETULE/SETUGT.)  Keeps the variable on the
  // LHS and lets us use BCS / BCC natively.
  if (auto *RhsConst = dyn_cast<ConstantSDNode>(RHS)) {
    int64_t V = RhsConst->getSExtValue();
    uint64_t UV = (uint64_t)V & 0xFFFF;
    if (CC == ISD::SETULE && UV < 0xffff) {
      RHS = DAG.getConstant(UV + 1, DL, RHS.getValueType());
      CC = ISD::SETULT;
    } else if (CC == ISD::SETUGT && UV < 0xffff) {
      RHS = DAG.getConstant(UV + 1, DL, RHS.getValueType());
      CC = ISD::SETUGE;
    } else if (CC == ISD::SETLE && V < 0x7fff) {
      // Reachable only when SignedCmp transform was skipped (i8 case
      // before promoteI8Cmp could get it, or non-i16 in the future).
      RHS = DAG.getConstant(V + 1, DL, RHS.getValueType());
      CC = ISD::SETLT;
    } else if (CC == ISD::SETGT && V < 0x7fff) {
      RHS = DAG.getConstant(V + 1, DL, RHS.getValueType());
      CC = ISD::SETGE;
    }
  }

  W65816CC::CondCode TCC = mapCC(CC);
  if (TCC == W65816CC::COND_INVALID) {
    // Try swapping operands first — preferable since it leaves us with
    // a single-Bxx form.  But reject the swap if it would put a load on
    // the LHS (we can't pattern-match cmp(load,reg) without spilling A).
    bool RhsIsLoad = isa<LoadSDNode>(RHS.getNode());
    bool LhsIsLoad = isa<LoadSDNode>(LHS.getNode());
    bool SwapWouldHurt = RhsIsLoad && !LhsIsLoad;
    if (!SwapWouldHurt) {
      std::swap(LHS, RHS);
      CC = ISD::getSetCCSwappedOperands(CC);
      TCC = mapCC(CC);
    }
  }
  // Final fallback: GT/LE/UGT/ULE without a useful swap target.  Use a
  // multi-branch pseudo CC; the SELECT_CC16 custom inserter expands it
  // into a 3-BB diamond.  Only valid for SELECT_CC, not for BR_CC —
  // LowerBR_CC re-routes those through SETCC + BR_CC NE.
  if (TCC == W65816CC::COND_INVALID) {
    switch (CC) {
    case ISD::SETGT:  TCC = W65816CC::COND_GT_MB; break;
    case ISD::SETLE:  TCC = W65816CC::COND_LE_MB; break;
    case ISD::SETUGT: TCC = W65816CC::COND_HI_MB; break;
    case ISD::SETULE: TCC = W65816CC::COND_LS_MB; break;
    default: break;
    }
  }
  return TCC;
}

// Wide32 build/extract helpers, used by LowerLoad/Store/Extend/Truncate/
// I32Bin/BR_CC to construct or destructure i32 SDValues across the
// sub_lo / sub_hi halves of the Wide32 register class.
static SDValue buildWide32(SelectionDAG &DAG, const SDLoc &DL,
                           SDValue Lo, SDValue Hi) {
  SDValue RC = DAG.getTargetConstant(W65816::Wide32RegClassID, DL, MVT::i32);
  SDValue SubLo = DAG.getTargetConstant(llvm::sub_lo, DL, MVT::i32);
  SDValue SubHi = DAG.getTargetConstant(llvm::sub_hi, DL, MVT::i32);
  SDNode *RS = DAG.getMachineNode(TargetOpcode::REG_SEQUENCE, DL, MVT::i32,
                                  {RC, Lo, SubLo, Hi, SubHi});
  return SDValue(RS, 0);
}
// Look through a buildWide32(Lo, Hi) -> REG_SEQUENCE(RC, Lo, sub_lo,
// Hi, sub_hi) pair: if X is exactly that machine node, return the
// matching half operand directly.  Avoids a TargetExtractSubreg that
// would re-enter the SDAG combiner and re-build the i32 constant /
// pair, looping forever (observed as OOM in the combiner on `*t = 0`).
static SDValue lookThroughRegSeq(SDValue X, unsigned WantSub) {
  if (!X.getNode() || !X.isMachineOpcode()) return SDValue();
  if (X.getMachineOpcode() != TargetOpcode::REG_SEQUENCE) return SDValue();
  // Layout: op0 = RC, then (Reg, SubIdx) pairs.
  for (unsigned i = 1; i + 1 < X.getNumOperands(); i += 2) {
    SDValue SubIdx = X.getOperand(i + 1);
    auto *CIdx = dyn_cast<ConstantSDNode>(SubIdx);
    if (!CIdx) continue;
    if (CIdx->getZExtValue() == WantSub)
      return X.getOperand(i);
  }
  return SDValue();
}
// The i16 low half of an i32 extension LowerExtend has not lowered yet
// (its operand, widened from i8 / i1 the way LowerExtend widens it), or
// null for anything else.
static SDValue extendSource(SelectionDAG &DAG, const SDLoc &DL, SDValue X) {
  unsigned Opc = X.getOpcode();
  if (X.getValueType() != MVT::i32 ||
      (Opc != ISD::ZERO_EXTEND && Opc != ISD::SIGN_EXTEND &&
       Opc != ISD::ANY_EXTEND))
    return SDValue();
  SDValue In = X.getOperand(0);
  if (In.getValueType() == MVT::i8 || In.getValueType() == MVT::i1)
    return DAG.getNode(Opc, DL, MVT::i16, In);
  return In.getValueType() == MVT::i16 ? In : SDValue();
}
static SDValue extractWide32Lo(SelectionDAG &DAG, const SDLoc &DL, SDValue X) {
  // For constants, materialise the lo half as an i16 constant directly
  // — getTargetExtractSubreg on a Constant SDNode produces a malformed
  // MachineSDNode (constants don't carry sub-regs) and triggers
  // SDAG combine loops downstream.
  if (auto *C = dyn_cast<ConstantSDNode>(X)) {
    return DAG.getConstant(C->getZExtValue() & 0xFFFFu, DL, MVT::i16);
  }
  // For un-lowered GlobalAddress / ExternalSymbol nodes (which reach
  // here when the store-lowering runs before LowerOperation has split
  // the constant into a Wide32 pair), emit a fresh Wrapper / WrapperBank
  // pair directly.  getTargetExtractSubreg on a GlobalAddress node
  // produces a malformed result (no sub-reg info on a non-register).
  if (auto *GA = dyn_cast<GlobalAddressSDNode>(X)) {
    SDValue T = DAG.getTargetGlobalAddress(GA->getGlobal(), DL, MVT::i16,
                                           GA->getOffset());
    return DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, T);
  }
  if (auto *ES = dyn_cast<ExternalSymbolSDNode>(X)) {
    SDValue T = DAG.getTargetExternalSymbol(ES->getSymbol(), MVT::i16);
    return DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, T);
  }
  if (SDValue Half = lookThroughRegSeq(X, llvm::sub_lo))
    return Half;
  return DAG.getTargetExtractSubreg(llvm::sub_lo, DL, MVT::i16, X);
}
static SDValue extractWide32Hi(SelectionDAG &DAG, const SDLoc &DL, SDValue X) {
  if (auto *C = dyn_cast<ConstantSDNode>(X)) {
    return DAG.getConstant((C->getZExtValue() >> 16) & 0xFFFFu, DL, MVT::i16);
  }
  if (auto *GA = dyn_cast<GlobalAddressSDNode>(X)) {
    SDValue T = DAG.getTargetGlobalAddress(GA->getGlobal(), DL, MVT::i16,
                                           GA->getOffset());
    return DAG.getNode(W65816ISD::WrapperBank, DL, MVT::i16, T);
  }
  if (auto *ES = dyn_cast<ExternalSymbolSDNode>(X)) {
    SDValue T = DAG.getTargetExternalSymbol(ES->getSymbol(), MVT::i16);
    return DAG.getNode(W65816ISD::WrapperBank, DL, MVT::i16, T);
  }
  if (SDValue Half = lookThroughRegSeq(X, llvm::sub_hi))
    return Half;
  // The high half LowerExtend gives an extension it has not reached yet:
  // a known zero (an i32 shift of a zero-extended index computed it with
  // a constant-zero operand the DAG could no longer fold), the sign fill,
  // or undef.
  if (SDValue In = extendSource(DAG, DL, X)) {
    if (X.getOpcode() == ISD::ZERO_EXTEND)
      return DAG.getConstant(0, DL, MVT::i16);
    if (X.getOpcode() == ISD::SIGN_EXTEND)
      return DAG.getNode(ISD::SRA, DL, MVT::i16, In,
                         DAG.getConstant(15, DL, MVT::i16));
    return DAG.getUNDEF(MVT::i16);
  }
  return DAG.getTargetExtractSubreg(llvm::sub_hi, DL, MVT::i16, X);
}

// Match `Ptr = REG_SEQUENCE(ADDC(BaseLo, KLo), sub_lo,
//                          ADDE(BaseHi,   0,  carry), sub_hi)` shape
// produced by LowerI32Bin for `(add Wide32, const)` where the constant
// fits an unsigned 16-bit Y (KHi must be 0).  Returns true with OutBase
// = buildWide32(BaseLo, BaseHi) and OutOff = KLo on a successful peel.
// The bank-byte carry-in is intentionally dropped: the `[dp],Y` deref
// adds Y to the 24-bit pointer without propagating beyond 16 bits.
// Caller's responsibility that the target object doesn't span a bank.
static bool peelPtr32OffsetOnce(SelectionDAG &DAG, SDLoc DL, SDValue Ptr,
                                SDValue &OutBase, uint16_t &OutOff) {
  if (Ptr.getValueType() != MVT::i32) return false;
  // Pre-LowerI32Bin shape: `ISD::ADD(BaseWide32, i32 const)`.  LowerLoad
  // runs before LowerI32Bin in legalization order, so the ADD is still
  // visible as an ISD::ADD when LowerLoad inspects Ptr.
  if (Ptr.getOpcode() == ISD::ADD) {
    SDValue L = Ptr.getOperand(0);
    SDValue R = Ptr.getOperand(1);
    // The constant may already be split into a REG_SEQUENCE of its
    // halves (LowerI32Constant runs on it first when the ADD's other
    // operand was lowered earlier).
    auto constOf = [](SDValue V, uint64_t &Out) {
      if (auto *C = dyn_cast<ConstantSDNode>(V)) {
        Out = C->getZExtValue();
        return true;
      }
      auto *CL = dyn_cast_or_null<ConstantSDNode>(
          lookThroughRegSeq(V, llvm::sub_lo).getNode());
      auto *CH = dyn_cast_or_null<ConstantSDNode>(
          lookThroughRegSeq(V, llvm::sub_hi).getNode());
      if (!CL || !CH)
        return false;
      Out = (CL->getZExtValue() & 0xFFFFu) |
            ((CH->getZExtValue() & 0xFFFFu) << 16);
      return true;
    };
    uint64_t K = 0;
    if (!constOf(R, K)) {
      if (!constOf(L, K)) return false;
      L = R;
    }
    if (K == 0 || K > 0xFFFFu) return false;
    OutOff = (uint16_t)K;
    OutBase = L;
    return true;
  }
  // Post-LowerI32Bin shape (REG_SEQUENCE of ADDC/ADDE).  May not occur
  // in practice given the ADD path above, but kept for robustness.
  if (!Ptr.getNode() || !Ptr.isMachineOpcode()) return false;
  if (Ptr.getMachineOpcode() != TargetOpcode::REG_SEQUENCE) return false;
  SDValue Lo = lookThroughRegSeq(Ptr, llvm::sub_lo);
  SDValue Hi = lookThroughRegSeq(Ptr, llvm::sub_hi);
  if (!Lo || !Hi) return false;
  if (Lo.getOpcode() != ISD::ADDC) return false;
  if (Hi.getOpcode() != ISD::ADDE) return false;
  if (Hi.getOperand(2) != Lo.getValue(1)) return false;
  auto *KLo = dyn_cast<ConstantSDNode>(Lo.getOperand(1));
  auto *KHi = dyn_cast<ConstantSDNode>(Hi.getOperand(1));
  if (!KLo || !KHi) return false;
  if (KHi->getZExtValue() != 0) return false;
  uint64_t K = KLo->getZExtValue() & 0xFFFFu;
  if (K == 0) return false;
  OutOff = (uint16_t)K;
  OutBase = buildWide32(DAG, DL, Lo.getOperand(0), Hi.getOperand(0));
  return true;
}

// Peel every constant offset off Ptr, not just the outermost: an i32
// load or store at `p + K` is split into halves at `p + K` and
// `(p + K) + 2`, and the inner add has two users, so the combiner does
// not reassociate the second.  Peeling one level left the high half
// addressed through the computed `p + K` -- an i32 add and a staging of
// its result into $E0 / $E2 per access -- instead of `[p],Y` with
// Y = K + 2.  Offsets add up while they fit Y.
static bool peelPtr32Offset(SelectionDAG &DAG, SDLoc DL, SDValue Ptr,
                            SDValue &OutBase, uint16_t &OutOff) {
  SDValue Base;
  uint16_t Off = 0;
  if (!peelPtr32OffsetOnce(DAG, DL, Ptr, Base, Off))
    return false;
  uint32_t Total = Off;
  SDValue Inner;
  uint16_t InnerOff = 0;
  while (peelPtr32OffsetOnce(DAG, DL, Base, Inner, InnerOff) &&
         Total + InnerOff <= 0xFFFFu) {
    Total += InnerOff;
    Base = Inner;
  }
  OutBase = Base;
  OutOff = (uint16_t)Total;
  return true;
}

// `P = Base + zext(V)` for a 16-bit V, in each shape it reaches LowerLoad
// in: (add Base, (zext V)) -- or sext of a value whose sign bit is known
// clear --, (add Base, REG_SEQUENCE(V, 0)) once LowerExtend has run,
// (add Base, X) for any X whose high word is known zero, and LowerI32Bin's
// REG_SEQUENCE(ADDC(BaseLo, V), ADDE(BaseHi, 0)).
static bool matchZextIndexAdd(SelectionDAG &DAG, const SDLoc &DL, SDValue P,
                              SDValue &Base, SDValue &V) {
  if (P.getValueType() != MVT::i32)
    return false;
  auto zextOf = [&](SDValue X, SDValue &Out) {
    if (X.getOpcode() == ISD::ZERO_EXTEND ||
        (X.getOpcode() == ISD::SIGN_EXTEND &&
         DAG.SignBitIsZero(X.getOperand(0)))) {
      SDValue In = X.getOperand(0);
      if (In.getValueType() == MVT::i16) {
        Out = In;
        return true;
      }
      if (In.getValueType() == MVT::i8 || In.getValueType() == MVT::i1) {
        Out = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i16, In);
        return true;
      }
      return false;
    }
    if (X.isMachineOpcode() &&
        X.getMachineOpcode() == TargetOpcode::REG_SEQUENCE) {
      SDValue Lo = lookThroughRegSeq(X, llvm::sub_lo);
      SDValue Hi = lookThroughRegSeq(X, llvm::sub_hi);
      auto *HiC = dyn_cast_or_null<ConstantSDNode>(Hi.getNode());
      if (Lo && HiC && HiC->isZero() && !isa<ConstantSDNode>(Lo)) {
        Out = Lo;
        return true;
      }
      return false;
    }
    // Anything else whose high word is known zero: a zero-extending load
    // (an argument's `zeroext` byte read off the stack), a mask, ...
    if (!isa<ConstantSDNode>(X) &&
        DAG.computeKnownBits(X).countMinLeadingZeros() >= 16) {
      Out = DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, X);
      return true;
    }
    return false;
  };
  if (P.getOpcode() == ISD::ADD) {
    for (unsigned I = 0; I < 2; ++I) {
      if (zextOf(P.getOperand(1 - I), V)) {
        Base = P.getOperand(I);
        return true;
      }
    }
    return false;
  }
  if (!P.isMachineOpcode() ||
      P.getMachineOpcode() != TargetOpcode::REG_SEQUENCE)
    return false;
  SDValue Lo = lookThroughRegSeq(P, llvm::sub_lo);
  SDValue Hi = lookThroughRegSeq(P, llvm::sub_hi);
  if (!Lo || !Hi || Lo.getOpcode() != ISD::ADDC ||
      Hi.getOpcode() != ISD::ADDE || Hi.getOperand(2) != Lo.getValue(1))
    return false;
  for (unsigned I = 0; I < 2; ++I) {
    auto *HiK = dyn_cast<ConstantSDNode>(Hi.getOperand(1 - I));
    if (HiK && HiK->isZero() &&
        !isa<ConstantSDNode>(Lo.getOperand(1 - I))) {
      V = Lo.getOperand(1 - I);
      Base = buildWide32(DAG, DL, Lo.getOperand(I), Hi.getOperand(I));
      return true;
    }
  }
  return false;
}

// `Ptr = Base + zext(Idx) + Off` with Idx + Off provably below 0x10000:
// the deref puts Idx + Off in Y (`[dp],Y` adds Y to the whole 24-bit
// pointer, as the i32 add carried into the bank byte), so the address
// costs no i32 add and no staging of a computed pointer.  `p[i]` with an
// unsigned 8-bit index, or any 16-bit one at offset 0, takes this form.
static bool peelPtr32Index(SelectionDAG &DAG, const SDLoc &DL, SDValue Ptr,
                           SDValue &OutBase, SDValue &OutIdx,
                           uint16_t &OutOff) {
  uint32_t K = 0;
  SDValue P = Ptr;
  SDValue B;
  uint16_t O = 0;
  if (peelPtr32Offset(DAG, DL, P, B, O)) {
    P = B;
    K = O;
  }
  SDValue Base;
  SDValue V;
  // An address several accesses share (`row[0] .. row[15]` off one
  // `row = base + (i << 5)`) is better built once: each Idx access pays
  // `lda i ; clc ; adc #k ; tay` against one i32 add and an `ldy #k`.
  // Two uses are the halves of one i32 access.
  if (P.getNode()->use_size() > 2 ||
      !matchZextIndexAdd(DAG, DL, P, Base, V))
    return false;
  if (peelPtr32Offset(DAG, DL, Base, B, O) && K + O <= 0xFFFFu) {
    Base = B;
    K += O;
  }
  KnownBits KB = DAG.computeKnownBits(V);
  if (KB.getMaxValue().getZExtValue() + K > 0xFFFFu)
    return false;
  OutBase = Base;
  OutIdx = V;
  OutOff = (uint16_t)K;
  return true;
}

// The integer predicates lowerI32Cmp handles (every one C can produce).
static bool isI32CmpCC(ISD::CondCode CC) {
  switch (CC) {
  case ISD::SETEQ:  case ISD::SETNE:
  case ISD::SETULT: case ISD::SETULE: case ISD::SETUGT: case ISD::SETUGE:
  case ISD::SETLT:  case ISD::SETLE:  case ISD::SETGT:  case ISD::SETGE:
    return true;
  default:
    return false;
  }
}

// An i64 == / != and a sign test (x < 0, x > -1) are left to the type
// legalizer, whose expansions -- (lo ^ lo') | (hi ^ hi') == 0, or the high
// half alone -- work on the i32 halves and fold constant halves there.  The
// other relational predicates are lowered here: the generic expansion nests
// per-half compares in selects.
static bool isI64EqNe(SDValue LHS, SDValue RHS, ISD::CondCode CC) {
  if (LHS.getValueType() != MVT::i64)
    return false;
  if (CC == ISD::SETEQ || CC == ISD::SETNE)
    return true;
  return (CC == ISD::SETLT && isNullConstant(RHS)) ||
         (CC == ISD::SETGT && isAllOnesConstant(RHS));
}

// An i32 or i64 compare reduced to something one flag test can consume.
// Either an equivalent i16 compare (L16 CC16 R16; Glue is null), which the
// caller feeds back through the i16 BR_CC / SETCC / SELECT_CC paths, or the
// flags of a CMP/SBC chain (Glue) that the caller tests with TCC.
struct I32CmpLowering {
  SDValue L16;
  SDValue R16;
  ISD::CondCode CC16 = ISD::SETCC_INVALID;
  SDValue Glue;
  W65816CC::CondCode TCC = W65816CC::COND_INVALID;
};

// The four i16 words of the i64 value V, least significant first, appended
// to Words.  An i64 compare is lowered while the type legalizer is still
// splitting i64 values into i32 halves: EXTRACT_ELEMENT names a half, which
// the legalizer resolves once V is expanded, and the sub-register extracts
// of it are machine nodes nothing folds.  So constants, AND / OR / XOR with
// a constant and zero extensions are taken apart here instead, where the
// words they make constant still fold: a mask test such as softDouble's
// `(x & ~sign) > inf` then compares x's words, not materialised all-ones
// and zero words.
static void i64Words(SelectionDAG &DAG, const SDLoc &DL, SDValue V,
                     SmallVectorImpl<SDValue> &Words, unsigned Depth = 0) {
  auto word = [&](uint64_t K, unsigned I) {
    return DAG.getConstant((K >> (16 * I)) & 0xFFFFu, DL, MVT::i16);
  };
  if (auto *C = dyn_cast<ConstantSDNode>(V)) {
    for (unsigned I = 0; I != 4; ++I)
      Words.push_back(word(C->getZExtValue(), I));
    return;
  }
  unsigned Opc = V.getOpcode();
  if (Depth < 4 && (Opc == ISD::AND || Opc == ISD::OR || Opc == ISD::XOR) &&
      isa<ConstantSDNode>(V.getOperand(1))) {
    SmallVector<SDValue, 4> X;
    i64Words(DAG, DL, V.getOperand(0), X, Depth + 1);
    uint64_t K = V.getConstantOperandVal(1);
    for (unsigned I = 0; I != 4; ++I)
      Words.push_back(DAG.getNode(Opc, DL, MVT::i16, X[I], word(K, I)));
    return;
  }
  if (Opc == ISD::ZERO_EXTEND && V.getOperand(0).getValueType() == MVT::i32) {
    SDValue X = V.getOperand(0);
    SDValue Zero = DAG.getConstant(0, DL, MVT::i16);
    Words.append({extractWide32Lo(DAG, DL, X), extractWide32Hi(DAG, DL, X),
                  Zero, Zero});
    return;
  }
  for (unsigned H = 0; H != 2; ++H) {
    SDValue Half = DAG.getNode(ISD::EXTRACT_ELEMENT, DL, MVT::i32, V,
                               DAG.getIntPtrConstant(H, DL));
    Words.push_back(extractWide32Lo(DAG, DL, Half));
    Words.push_back(extractWide32Hi(DAG, DL, Half));
  }
}

// The i16 words of an i32 or i64 compare operand, least significant first.
static SmallVector<SDValue, 4> cmpWords(SelectionDAG &DAG, const SDLoc &DL,
                                        SDValue V) {
  SmallVector<SDValue, 4> Words;
  if (V.getValueType() == MVT::i64) {
    i64Words(DAG, DL, V, Words);
  } else {
    Words.push_back(extractWide32Lo(DAG, DL, V));
    Words.push_back(extractWide32Hi(DAG, DL, V));
  }
  return Words;
}

// Lower an i32 or i64 compare without materialising per-word booleans.  The
// old i32 lowering built (hiLT | (hiEQ & loLT)) out of three i16 setcc
// diamonds plus an AND and an OR, then branched on the result: ~40
// instructions and three stack temporaries for one `i < n`, the dominant
// cost of every 32-bit loop.  The generic i64 expansion nested that twice.
//
// Ordered predicates use the classic 65xx multi-precision compare:
//   lda lhs.w0 ; cmp rhs.w0 ; lda lhs.w1 ; sbc rhs.w1 [; ... w2, w3]
// The CMP leaves C = no-borrow of the low words, each SBC folds the borrow
// into the next words, so C ends up as the unsigned (lhs >= rhs).  No
// branch, no temporary, one BCC/BCS.  The SBCs' results are dead; only C
// matters, and neither LDA nor any other N/Z-only op between them (the
// reload of the next word) touches C.  Signed predicates test the sign of
// the top words' SBC, put right where it overflowed (emitSignedDiff).
// Against a constant they bias both top words by 0x8000 first, which turns
// signed order into unsigned order (the same trick normalizeCC uses for
// i16); the constant's bias folds away.
//
// EQ/NE reduce to one i16 test: the OR of every (lhs.wN ^ rhs.wN) is zero
// exactly when the words match, and an XOR with a constant 0 word folds, so
// `x == 5` is just `lda lo ; eor #5 ; ora hi ; beq`.
static I32CmpLowering lowerI32Cmp(SelectionDAG &DAG, const SDLoc &DL,
                                  SDValue LHS, SDValue RHS,
                                  ISD::CondCode CC) {
  I32CmpLowering R;
  EVT VT = LHS.getValueType();
  // CMP / SBC want the comparand (constant or memory) on the right.
  if (isa<ConstantSDNode>(LHS) && !isa<ConstantSDNode>(RHS)) {
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
  }

  if (CC == ISD::SETEQ || CC == ISD::SETNE) {
    SmallVector<SDValue, 4> L = cmpWords(DAG, DL, LHS);
    // x == 0 / x != 0 needs no XOR at all: (lo | hi) == 0.  Hot in
    // `while (x)` and in every count-down loop.
    bool Zero = isNullConstant(RHS);
    SmallVector<SDValue, 4> Rw;
    if (!Zero)
      Rw = cmpWords(DAG, DL, RHS);
    SDValue Acc;
    for (unsigned K = 0; K != L.size(); ++K) {
      SDValue W = Zero ? L[K] : DAG.getNode(ISD::XOR, DL, MVT::i16, L[K], Rw[K]);
      Acc = Acc ? DAG.getNode(ISD::OR, DL, MVT::i16, Acc, W) : W;
    }
    R.L16 = Acc;
    R.R16 = DAG.getConstant(0, DL, MVT::i16);
    R.CC16 = CC;
    return R;
  }

  // Fold the non-strict forms against a constant into strict ones
  // (x <= K is x < K+1), unless K+1 would wrap.  Then only the four
  // predicates the CMP/SBC chain answers directly remain.
  if (auto *KC = dyn_cast<ConstantSDNode>(RHS)) {
    const APInt &K = KC->getAPIntValue();
    bool UMax = K.isMaxValue();
    bool SMax = K.isMaxSignedValue();
    ISD::CondCode Strict = ISD::SETCC_INVALID;
    if (CC == ISD::SETULE && !UMax)
      Strict = ISD::SETULT;
    else if (CC == ISD::SETUGT && !UMax)
      Strict = ISD::SETUGE;
    else if (CC == ISD::SETLE && !SMax)
      Strict = ISD::SETLT;
    else if (CC == ISD::SETGT && !SMax)
      Strict = ISD::SETGE;
    if (Strict != ISD::SETCC_INVALID) {
      CC = Strict;
      RHS = DAG.getConstant(K + 1, DL, VT);
    }
  }
  // x <= y is y >= x, x > y is y < x: swap rather than add a second branch.
  switch (CC) {
  case ISD::SETULE: case ISD::SETUGT: case ISD::SETLE: case ISD::SETGT:
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
    break;
  default:
    break;
  }

  SmallVector<SDValue, 4> L = cmpWords(DAG, DL, LHS);
  SmallVector<SDValue, 4> Rw = cmpWords(DAG, DL, RHS);
  // A constant low word of 0 makes its CMP always leave C = 1, so the next
  // SBC is just a CMP: drop such words.  When only the top word is left the
  // whole compare is the i16 compare of the top words with the same
  // predicate (x < 0x30000 is hi < 3, and signed x < 0 is hi < 0).
  unsigned First = 0;
  while (First + 1 != L.size() && isNullConstant(Rw[First]))
    ++First;
  if (First + 1 == L.size()) {
    R.L16 = L.back();
    R.R16 = Rw.back();
    R.CC16 = CC;
    return R;
  }

  bool Signed = (CC == ISD::SETLT || CC == ISD::SETGE);
  if (Signed && !isa<ConstantSDNode>(Rw.back())) {
    // The whole difference's top word: signed as an i16's (emitSignedDiff).
    SDValue Flags = DAG.getNode(W65816ISD::CMP, DL, MVT::Glue, L[First],
                                Rw[First]);
    SDValue Top;
    for (unsigned K = First + 1; K != L.size(); ++K) {
      Top = DAG.getNode(ISD::SUBE, DL, DAG.getVTList(MVT::i16, MVT::Glue),
                        L[K], Rw[K], Flags);
      Flags = Top.getValue(1);
    }
    R.L16 = DAG.getNode(W65816ISD::SIGN_FIX, DL, MVT::i16, Top, Flags);
    R.R16 = DAG.getConstant(0, DL, MVT::i16);
    R.CC16 = CC;
    return R;
  }
  if (Signed) {
    SDValue Bias = DAG.getConstant(0x8000, DL, MVT::i16);
    L.back() = DAG.getNode(ISD::XOR, DL, MVT::i16, L.back(), Bias);
    Rw.back() = DAG.getNode(ISD::XOR, DL, MVT::i16, Rw.back(), Bias);
  }
  SDValue Flags = DAG.getNode(W65816ISD::CMP, DL, MVT::Glue, L[First],
                              Rw[First]);
  for (unsigned K = First + 1; K != L.size(); ++K)
    Flags = DAG.getNode(ISD::SUBE, DL, DAG.getVTList(MVT::i16, MVT::Glue),
                        L[K], Rw[K], Flags).getValue(1);
  R.Glue = Flags;
  R.TCC = (CC == ISD::SETULT || CC == ISD::SETLT) ? W65816CC::COND_LO
                                                  : W65816CC::COND_HS;
  return R;
}

SDValue W65816TargetLowering::LowerBR_CC(SDValue Op, SelectionDAG &DAG) const {
  SDValue Chain  = Op.getOperand(0);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(1))->get();
  SDValue LHS    = Op.getOperand(2);
  SDValue RHS    = Op.getOperand(3);
  SDValue Dest   = Op.getOperand(4);
  SDLoc DL(Op);
  EVT VT = LHS.getValueType();
  // i32 / i64 BR_CC: a CMP/SBC chain feeding one Bxx, or an equivalent i16
  // compare that re-enters this function (see lowerI32Cmp).
  if (isI64EqNe(LHS, RHS, CC))
    return SDValue();
  if (VT == MVT::i32 || VT == MVT::i64) {
    if (!isI32CmpCC(CC)) {
      reportUnsupported(DAG, DL, "unsupported i32 branch condition code");
      return Chain; // safe placeholder; the diagnostic fails compilation
    }
    I32CmpLowering C = lowerI32Cmp(DAG, DL, LHS, RHS, CC);
    if (!C.Glue)
      return DAG.getNode(ISD::BR_CC, DL, MVT::Other, Chain,
                         DAG.getCondCode(C.CC16), C.L16, C.R16, Dest);
    SDValue CCOp = DAG.getTargetConstant(C.TCC, DL, MVT::i8);
    return DAG.getNode(W65816ISD::BR_CC, DL, MVT::Other, Chain, Dest, CCOp,
                       C.Glue);
  }

  W65816CC::CondCode TCC = normalizeCC(LHS, RHS, CC, DAG, DL);
  if (TCC == W65816CC::COND_INVALID) {
    reportUnsupported(DAG, DL, "unsupported branch condition code");
    return Chain; // safe placeholder; the diagnostic fails compilation
  }

  // Multi-branch CCs only have inserter support via SELECT_CC16.  For
  // BR_CC, reroute through SETCC: materialise the boolean to A, then
  // branch on NE-vs-zero.  One extra LDA but always works.
  if (TCC >= W65816CC::COND_GT_MB) {
    SDValue Bool = DAG.getNode(ISD::SETCC, DL, VT, LHS, RHS,
                               DAG.getCondCode(CC));
    SDValue Zero = DAG.getConstant(0, DL, VT);
    return DAG.getNode(ISD::BR_CC, DL, MVT::Other, Chain,
                       DAG.getCondCode(ISD::SETNE), Bool, Zero, Dest);
  }

  SDValue Glue = DAG.getNode(W65816ISD::CMP, DL, MVT::Glue, LHS, RHS);
  SDValue CCOp = DAG.getTargetConstant(TCC, DL, MVT::i8);
  return DAG.getNode(W65816ISD::BR_CC, DL, MVT::Other, Chain, Dest, CCOp,
                     Glue);
}

// LowerBRIND — `brind (chain, target_ptr)`.  Computed-goto / IR
// `indirectbr` lowers to BRIND with a pointer-typed target.  Under
// p:32:16 (default datalayout) that pointer is i32, so the generic
// legalizer's "Cannot select brind" path fires unless we step in.
//
// Lowering strategy (mirrors __jsl_indir's mechanism):
//   1. If target is i32 (Wide32), extract sub_lo — only the 16-bit
//      offset within PBR matters because JMP (abs) keeps current PBR.
//   2. Store that i16, less 1, to direct page $B8 — the shared
//      __indirTarget slot (see libgcc.s for the full rationale).
//   3. Emit W65816ISD::BR_IND with the chained store — the BRINDpseudo
//      expands to `pei ($B8) ; rts`, and RTS adds the 1 back.
SDValue W65816TargetLowering::LowerBRIND(SDValue Op,
                                         SelectionDAG &DAG) const {
  SDValue Chain  = Op.getOperand(0);
  SDValue Target = Op.getOperand(1);
  SDLoc DL(Op);

  // Reduce the target to i16 — the low half of the (i32) pointer
  // holds the in-bank offset that JMP indirect dispatches through.
  SDValue Off16;
  if (Target.getValueType() == MVT::i32) {
    Off16 = extractWide32Lo(DAG, DL, Target);
  } else if (Target.getValueType() == MVT::i16) {
    Off16 = Target;
  } else {
    // Defensive: shouldn't happen with our current type-legalization,
    // but if it does, defer to the legalizer.
    return SDValue();
  }

  // Store the 16-bit target - 1 to DP $B8.  The (store Acc16, (iPTR timm))
  // tablegen pattern lowers this to STAabs ($00B8), which the AsmPrinter
  // emits as `sta $B8`, relative to D, where the jump reads it.
  Off16 = DAG.getNode(ISD::ADD, DL, MVT::i16, Off16,
                      DAG.getAllOnesConstant(DL, MVT::i16));
  //
  // CRITICAL: use TargetConstant (not Constant) so the i32 Constant is
  // NOT Custom-lowered through LowerI32Constant — which would split
  // 0x00B8 into a REG_SEQUENCE(0xB8, 0).  LowerStore then can't see
  // a clean ConstantSDNode at Ptr, mis-routes the i16 store to the
  // generic ST_PTR slow path ([E0],Y indirect-long with full Wide32
  // address staging), and creates significant Wide32 register pressure
  // — multi-cgoto VM interpreters with several BRINDs in one function
  // then over-pressure the regalloc and abort with "ran out of
  // registers".  With TargetConstant the tablegen pattern at
  // InstrInfo.td:433 fires directly: `sta $b8` — one instruction, no
  // Wide32 vreg, no DPF0/DPF1 staging.
  EVT PtrVT = getPointerTy(DAG.getDataLayout());
  SDValue Addr = DAG.getTargetConstant(0x00B8, DL, PtrVT);
  SDValue Store = DAG.getStore(Chain, DL, Off16, Addr,
                               MachinePointerInfo());

  // Emit the indirect jump.  W65816ISD::BR_IND has chain-only semantics
  // (no operand beyond chain) — the target is implicit ($B8).  The
  // store above sequences before the jump via the chain dependency.
  return DAG.getNode(W65816ISD::BR_IND, DL, MVT::Other, Store);
}

SDValue W65816TargetLowering::LowerSETCC(SDValue Op, SelectionDAG &DAG) const {
  // setcc lhs, rhs, cc  ->  select_cc lhs, rhs, 1, 0, cc.
  // The SELECT_CC then re-enters LowerOperation and we lower it via the
  // diamond-CFG path.  setBooleanContents(ZeroOrOne) means callers see
  // the result as a clean 0/1 value.
  SDValue LHS = Op.getOperand(0);
  SDValue RHS = Op.getOperand(1);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(2))->get();
  SDLoc DL(Op);
  EVT VT = Op.getValueType();
  // i32 / i64 SETCC: one select on the CMP/SBC chain's flags, or the
  // equivalent i16 SETCC (see lowerI32Cmp).  Result type is i16 (the
  // legalizer keeps the boolean result type narrow regardless of LHS
  // width).  i64 arrives here from the type legalizer (SETCC is Custom for
  // i64), before its operands are split.
  if (isI64EqNe(LHS, RHS, CC))
    return SDValue();
  if (LHS.getValueType() == MVT::i32 || LHS.getValueType() == MVT::i64) {
    if (!isI32CmpCC(CC)) {
      reportUnsupported(DAG, DL, "unsupported i32 comparison condition code");
      return DAG.getUNDEF(VT); // safe placeholder
    }
    I32CmpLowering C = lowerI32Cmp(DAG, DL, LHS, RHS, CC);
    if (!C.Glue)
      return DAG.getSetCC(DL, VT, C.L16, C.R16, C.CC16);
    // SELECT_CC16/8 are the only selects on raw flags; an i32 boolean
    // (the combiner folds a zext into the setcc) is the i16 one widened.
    EVT SelVT = VT == MVT::i32 ? EVT(MVT::i16) : VT;
    SDValue CCOp = DAG.getTargetConstant(C.TCC, DL, MVT::i8);
    SDValue Ops[] = {DAG.getConstant(1, DL, SelVT),
                     DAG.getConstant(0, DL, SelVT), CCOp, C.Glue};
    SDValue Bool = DAG.getNode(W65816ISD::SELECT_CC, DL, SelVT, Ops);
    if (SelVT != VT)
      Bool = buildWide32(DAG, DL, Bool, DAG.getConstant(0, DL, MVT::i16));
    return Bool;
  }
  SDValue One  = DAG.getConstant(1, DL, VT);
  SDValue Zero = DAG.getConstant(0, DL, VT);
  return DAG.getNode(ISD::SELECT_CC, DL, VT, LHS, RHS, One, Zero,
                     DAG.getCondCode(CC));
}

SDValue W65816TargetLowering::LowerSELECT_CC(SDValue Op,
                                             SelectionDAG &DAG) const {
  SDValue LHS    = Op.getOperand(0);
  SDValue RHS    = Op.getOperand(1);
  SDValue TVal   = Op.getOperand(2);
  SDValue FVal   = Op.getOperand(3);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(4))->get();
  SDLoc DL(Op);

  // Both arms the same value: no select.  The i32 splits below make these
  // -- a 0/1 boolean widened to i32 has 0 in both high halves -- and the
  // DAG combiner never sees them, as the legalizer lowers each new i16
  // SELECT_CC at once.  Left alone, each is a CMP, a branch to the next
  // instruction and a spilled PHI.
  if (TVal == FVal)
    return TVal;

  // i32 / i64 SELECT_CC.  An i8/i16 result selects straight on the CMP/SBC
  // chain's flags (or on the equivalent i16 compare).  An i32 result needs
  // two per-half selects and a glue value has only one consumer, so it
  // materialises the i16 boolean (LowerSETCC's wide path) and selects both
  // halves on that.  Never creates an i32 W65816::CMP (no pattern for it).
  // An i64 result was split into i32 ones by the type legalizer first.
  if (isI64EqNe(LHS, RHS, CC))
    return SDValue();
  if (LHS.getValueType() == MVT::i32 || LHS.getValueType() == MVT::i64) {
    if (Op.getValueType() != MVT::i32 && isI32CmpCC(CC)) {
      I32CmpLowering C = lowerI32Cmp(DAG, DL, LHS, RHS, CC);
      if (!C.Glue)
        return DAG.getSelectCC(DL, C.L16, C.R16, TVal, FVal, C.CC16);
      SDValue CCOp = DAG.getTargetConstant(C.TCC, DL, MVT::i8);
      SDValue Ops[] = {TVal, FVal, CCOp, C.Glue};
      return DAG.getNode(W65816ISD::SELECT_CC, DL, Op.getValueType(), Ops);
    }
    // Materialise the i16 boolean.
    SDValue Bool = DAG.getSetCC(DL, MVT::i16, LHS, RHS, CC);
    SDValue Zero = DAG.getConstant(0, DL, MVT::i16);
    if (Op.getValueType() == MVT::i32) {
      SDValue TLo = extractWide32Lo(DAG, DL, TVal);
      SDValue THi = extractWide32Hi(DAG, DL, TVal);
      SDValue FLo = extractWide32Lo(DAG, DL, FVal);
      SDValue FHi = extractWide32Hi(DAG, DL, FVal);
      SDValue Lo = DAG.getSelectCC(DL, Bool, Zero, TLo, FLo, ISD::SETNE);
      SDValue Hi = DAG.getSelectCC(DL, Bool, Zero, THi, FHi, ISD::SETNE);
      return buildWide32(DAG, DL, Lo, Hi);
    }
    return DAG.getSelectCC(DL, Bool, Zero, TVal, FVal, ISD::SETNE);
  }
  // SELECT_CC with i32 result (i16 LHS): split TVal/FVal into halves
  // and run a per-half i16 SELECT_CC sharing the same condition.
  if (Op.getValueType() == MVT::i32) {
    SDValue TLo = extractWide32Lo(DAG, DL, TVal);
    SDValue THi = extractWide32Hi(DAG, DL, TVal);
    SDValue FLo = extractWide32Lo(DAG, DL, FVal);
    SDValue FHi = extractWide32Hi(DAG, DL, FVal);
    SDValue Lo = DAG.getSelectCC(DL, LHS, RHS, TLo, FLo, CC);
    SDValue Hi = DAG.getSelectCC(DL, LHS, RHS, THi, FHi, CC);
    return buildWide32(DAG, DL, Lo, Hi);
  }

  W65816CC::CondCode TCC = normalizeCC(LHS, RHS, CC, DAG, DL);
  if (TCC == W65816CC::COND_INVALID) {
    reportUnsupported(DAG, DL, "unsupported select condition code");
    return DAG.getUNDEF(Op.getValueType()); // safe placeholder
  }

  SDValue Glue = DAG.getNode(W65816ISD::CMP, DL, MVT::Glue, LHS, RHS);
  SDValue CCOp = DAG.getTargetConstant(TCC, DL, MVT::i8);
  // SDTypeProfile declares 1 result (the selected value).  Earlier
  // code passed a 2-VT list (value + Glue) which was silently wrong
  // and trips an SDNode-validity assertion in assertions builds.
  SDValue Ops[] = {TVal, FVal, CCOp, Glue};
  return DAG.getNode(W65816ISD::SELECT_CC, DL, Op.getValueType(), Ops);
}

// i8 -> i16 sign extend.  Branchless 3-instruction trick:
//   sext(x) = ((x & 0xFF) ^ 0x80) - 0x80
// Verify:  x=0x00 -> 0x80 - 0x80 = 0x0000.  x=0x7F -> 0xFF - 0x80 = 0x7F.
//          x=0x80 -> 0x00 - 0x80 = 0xFF80 (-128).  x=0xFF -> 0x7F - 0x80
//          = 0xFFFF (-1).
// Lowers to: AND #$00FF; EOR #$0080; SEC; SBC #$0080  (10 bytes total,
// no branches, no temp slots — much cheaper than the SELECT_CC diamond
// version that produced ~14 instructions plus stack spills).
SDValue W65816TargetLowering::LowerSignExtend(SDValue Op,
                                              SelectionDAG &DAG) const {
  SDValue X = Op.getOperand(0);
  if (X.getValueType() != MVT::i8 || Op.getValueType() != MVT::i16)
    return SDValue();
  SDLoc DL(Op);
  SDValue Z = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i16, X);
  SDValue Sign = DAG.getConstant(0x0080, DL, MVT::i16);
  SDValue Xor = DAG.getNode(ISD::XOR, DL, MVT::i16, Z, Sign);
  return DAG.getNode(ISD::SUB, DL, MVT::i16, Xor, Sign);
}

// The abs-16 address of the global a pointer names, plus Extra bytes: a raw
// GlobalAddress / ExternalSymbol, a Wide32 built from Wrapper +
// WrapperBank of the same symbol, or one of those plus a constant.  Null for anything else (and for an
// external symbol with Extra, which cannot carry an offset).  Our globals
// live in the load segment crt0 pins to DBR, so the DBR-relative abs-16
// forms (LDA / STA abs) reach them, not the 14-byte [dp],Y path.
static SDValue foldGlobalAddr(SelectionDAG &DAG, const SDLoc &DL, SDValue Ptr,
                              int64_t Extra = 0) {
  auto wrapGlobal = [&](const GlobalAddressSDNode *GA) {
    return DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16,
                       DAG.getTargetGlobalAddress(GA->getGlobal(), DL,
                                                  MVT::i16,
                                                  GA->getOffset() + Extra));
  };
  auto wrapExtern = [&](const ExternalSymbolSDNode *ES) {
    if (Extra != 0)
      return SDValue();
    return DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16,
                       DAG.getTargetExternalSymbol(ES->getSymbol(),
                                                   MVT::i16));
  };
  if (auto *GA = dyn_cast<GlobalAddressSDNode>(Ptr))
    return wrapGlobal(GA);
  if (auto *ES = dyn_cast<ExternalSymbolSDNode>(Ptr))
    return wrapExtern(ES);
  // A field or element: (add global, K), as an i32 load / store's second
  // half is before the combiner folds K into the global's offset.
  if (Ptr.getOpcode() == ISD::ADD)
    if (auto *K = dyn_cast<ConstantSDNode>(Ptr.getOperand(1)))
      return foldGlobalAddr(DAG, DL, Ptr.getOperand(0),
                            Extra + K->getSExtValue());
  if (!Ptr.getNode()->isMachineOpcode() ||
      Ptr.getMachineOpcode() != TargetOpcode::REG_SEQUENCE)
    return SDValue();
  SDValue PLo, PHi;
  for (unsigned i = 1; i + 1 < Ptr.getNumOperands(); i += 2) {
    if (auto *CIdx = dyn_cast<ConstantSDNode>(Ptr.getOperand(i + 1))) {
      if (CIdx->getZExtValue() == llvm::sub_lo) PLo = Ptr.getOperand(i);
      else if (CIdx->getZExtValue() == llvm::sub_hi) PHi = Ptr.getOperand(i);
    }
  }
  if (!PLo || !PHi || PLo.getOpcode() != W65816ISD::Wrapper ||
      PHi.getOpcode() != W65816ISD::WrapperBank)
    return SDValue();
  SDValue WLo = PLo.getOperand(0);
  SDValue WHi = PHi.getOperand(0);
  auto *GLo = dyn_cast<GlobalAddressSDNode>(WLo);
  auto *GHi = dyn_cast<GlobalAddressSDNode>(WHi);
  auto *ELo = dyn_cast<ExternalSymbolSDNode>(WLo);
  auto *EHi = dyn_cast<ExternalSymbolSDNode>(WHi);
  if (GLo && GHi && GLo->getGlobal() == GHi->getGlobal() &&
      GLo->getOffset() == GHi->getOffset())
    return Extra == 0 ? PLo : wrapGlobal(GLo);
  if (ELo && EHi && StringRef(ELo->getSymbol()) == EHi->getSymbol())
    return Extra == 0 ? PLo : SDValue();
  return SDValue();
}

// The global (with its constant offset) a pointer operand is, in the
// shapes LowerLoad / LowerStore see it: a raw GlobalAddress, or the
// Wrapper / WrapperBank pair LowerGlobalAddress builds.
static const GlobalAddressSDNode *globalBaseOf(SDValue P) {
  if (auto *GA = dyn_cast<GlobalAddressSDNode>(P))
    return GA;
  SDValue Lo = lookThroughRegSeq(P, llvm::sub_lo);
  SDValue Hi = lookThroughRegSeq(P, llvm::sub_hi);
  if (!Lo || !Hi || Lo.getOpcode() != W65816ISD::Wrapper ||
      Hi.getOpcode() != W65816ISD::WrapperBank)
    return nullptr;
  auto *GLo = dyn_cast<GlobalAddressSDNode>(Lo.getOperand(0));
  auto *GHi = dyn_cast<GlobalAddressSDNode>(Hi.getOperand(0));
  if (!GLo || !GHi || GLo->getGlobal() != GHi->getGlobal() ||
      GLo->getOffset() != GHi->getOffset())
    return nullptr;
  return GLo;
}

// X * K (VT i16 or i32) as shifts and adds when K's signed-digit (non-
// adjacent) form has at most MaxDigits digits -- `x * 200` is (x << 8) -
// (x << 6) + (x << 3), a few dozen cycles against a multiply libcall.
// Each shift continues from the previous term.  Null when K takes more.
static SDValue mulConstShiftAdd(SelectionDAG &DAG, const SDLoc &DL, EVT VT,
                                SDValue X, uint64_t K, unsigned MaxDigits) {
  unsigned Bits = VT.getSizeInBits();
  K &= Bits == 16 ? 0xFFFFull : 0xFFFFFFFFull;
  if (K == 0)
    return DAG.getConstant(0, DL, VT);
  // K's plain binary digits when they are as few: adds only, which take
  // their operands in either order, and the top shift a bit shorter
  // (x * 50 = 32x + 16x + 2x, not 64x - 16x + 2x).
  unsigned Signed = llvm::popcount((K ^ (K * 3)) & (Bits == 16 ? 0x1FFFEull
                                                              : 0x1FFFFFFFEull));
  bool Plain = llvm::popcount(K) <= Signed;
  SmallVector<std::pair<unsigned, int>, 8> Digits;
  uint64_t R = K;
  for (unsigned B = 0; R != 0 && B < Bits; ++B, R >>= 1) {
    if ((R & 1) == 0)
      continue;
    int D = !Plain && (R & 3) == 3 ? -1 : 1;
    Digits.push_back({B, D});
    R = D > 0 ? R - 1 : R + 1;
  }
  if (Digits.size() > MaxDigits)
    return SDValue();
  SDValue Term = X;
  unsigned Prev = 0;
  SDValue Sum;
  SmallVector<SDValue, 2> Neg;
  for (auto [B, D] : Digits) {
    if (B != Prev)
      Term = DAG.getNode(ISD::SHL, DL, VT, Term,
                         DAG.getConstant(B - Prev, DL, MVT::i16));
    Prev = B;
    if (D < 0)
      Neg.push_back(Term);
    else
      Sum = Sum ? DAG.getNode(ISD::ADD, DL, VT, Sum, Term) : Term;
  }
  if (!Sum)
    Sum = DAG.getConstant(0, DL, VT);
  for (SDValue T : Neg)
    Sum = DAG.getNode(ISD::SUB, DL, VT, Sum, T);
  return Sum;
}

// X * K in 16 bits: shifts and adds for up to three signed digits, else
// a plain MUL (the __mulhi3 call).
static SDValue mulConst16(SelectionDAG &DAG, const SDLoc &DL, SDValue X,
                          uint64_t K) {
  if (SDValue R = mulConstShiftAdd(DAG, DL, MVT::i16, X, K, 3))
    return R;
  return DAG.getNode(ISD::MUL, DL, MVT::i16, X,
                     DAG.getConstant(K & 0xFFFFu, DL, MVT::i16));
}

// The low word of an i32 value, computed in 16 bits where the low word
// depends on nothing above it: extensions, shifts left, adds,
// multiplies and logic distribute over the truncation.  Anything else
// is a TRUNCATE of the i32 value.
static SDValue lowWord(SelectionDAG &DAG, const SDLoc &DL, SDValue X,
                       unsigned Depth = 0) {
  if (X.getValueType() == MVT::i16)
    return X;
  if (auto *C = dyn_cast<ConstantSDNode>(X))
    return DAG.getConstant(C->getZExtValue() & 0xFFFFu, DL, MVT::i16);
  unsigned Opc = X.getOpcode();
  if (Opc == ISD::ZERO_EXTEND || Opc == ISD::SIGN_EXTEND ||
      Opc == ISD::ANY_EXTEND) {
    SDValue In = X.getOperand(0);
    if (In.getValueType() == MVT::i16)
      return In;
    if (In.getValueType() == MVT::i8 || In.getValueType() == MVT::i1)
      return DAG.getNode(Opc, DL, MVT::i16, In);
  }
  if (Depth < 4 && X.getValueType() == MVT::i32) {
    // A right shift's low word needs the high word only when that is
    // not known zero.
    if (Opc == ISD::SHL || Opc == ISD::SRL || Opc == ISD::SRA)
      if (auto *C = dyn_cast<ConstantSDNode>(X.getOperand(1)))
        if (C->getZExtValue() < 16 &&
            (Opc == ISD::SHL || DAG.computeKnownBits(X.getOperand(0))
                                        .countMinLeadingZeros() >= 16))
          return DAG.getNode(Opc == ISD::SHL ? ISD::SHL : ISD::SRL, DL,
                             MVT::i16,
                             lowWord(DAG, DL, X.getOperand(0), Depth + 1),
                             DAG.getConstant(C->getZExtValue(), DL, MVT::i16));
    if (Opc == ISD::MUL)
      for (unsigned I = 0; I < 2; ++I)
        if (auto *C = dyn_cast<ConstantSDNode>(X.getOperand(I)))
          return mulConst16(DAG, DL,
                            lowWord(DAG, DL, X.getOperand(1 - I), Depth + 1),
                            C->getZExtValue());
    if (Opc == ISD::ADD || Opc == ISD::SUB || Opc == ISD::MUL ||
        Opc == ISD::AND || Opc == ISD::OR || Opc == ISD::XOR)
      return DAG.getNode(Opc, DL, MVT::i16,
                         lowWord(DAG, DL, X.getOperand(0), Depth + 1),
                         lowWord(DAG, DL, X.getOperand(1), Depth + 1));
  }
  return DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, X);
}

// An extract of one half of a pair built since is that half.
static SDValue lookThroughExtract(SDValue V) {
  if (V.isMachineOpcode() &&
      V.getMachineOpcode() == TargetOpcode::EXTRACT_SUBREG)
    if (SDValue Half =
            lookThroughRegSeq(V.getOperand(0), V.getConstantOperandVal(1)))
      return Half;
  return V;
}

// The operand Sym and index Idx of an access to GV + K + X, X an i16.
//
// The CPU adds the index register, unsigned, to a 24-bit address:
//
//  - X known not negative: `lda G+K,x`.
//  - Otherwise X = -1 would reach G + 0xFFFF, in the next bank, not the
//    byte before G.  So the 16-bit sum G + K + X, the address within G's
//    bank, goes into the index register, and the operand names the bank
//    alone: `clc ; adc #G+K ; tax ; lda |0,x`, or `lda >^G,x` for a far
//    global.  It is right for an index of either sign as long as the access
//    is in G's bank, and costs 5 cycles more (none when K had to be added).
//    K is any constant (loop strength reduction makes G - 200000 + X), but
//    `#G+K` must stay in what the linker relocates with G: a K outside G is
//    added to X instead, except a small step back from a global in the data
//    bank, where the program's code comes first.
static void globalIndexOperands(SelectionDAG &DAG, const SDLoc &DL,
                                const GlobalValue *GV, int64_t K, SDValue X,
                                bool NonNeg, SDValue &Sym, SDValue &Idx) {
  uint64_t Size =
      GV->getValueType()->isSized()
          ? DAG.getDataLayout().getTypeAllocSize(GV->getValueType())
          : 0;
  bool Inside = K >= 0 && (K == 0 || uint64_t(K) < Size);
  bool Far = W65816Helpers::isFarGlobal(GV);
  if (NonNeg && Inside) {
    Sym = DAG.getTargetGlobalAddress(GV, DL, MVT::i16, K);
    Idx = X;
    return;
  }
  if (!Inside && (Far || K > 0 || K < -256)) {
    X = DAG.getNode(ISD::ADD, DL, MVT::i16, X,
                    DAG.getConstant(K & 0xFFFF, DL, MVT::i16));
    K = 0;
  }
  SDValue G = DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16,
                          DAG.getTargetGlobalAddress(GV, DL, MVT::i16, K));
  Idx = DAG.getNode(ISD::ADD, DL, MVT::i16, X, G);
  Sym = Far ? DAG.getTargetGlobalAddress(GV, DL, MVT::i16, 0,
                                         W65816Helpers::MO_BANK_BASE)
            : DAG.getTargetConstant(0, DL, MVT::i16);
}

// Sym, from globalIndexOperands, moved on by Off bytes.
static SDValue offsetGlobalIndexSym(SelectionDAG &DAG, const SDLoc &DL,
                                    SDValue Sym, int64_t Off) {
  if (auto *GA = dyn_cast<GlobalAddressSDNode>(Sym))
    return DAG.getTargetGlobalAddress(GA->getGlobal(), DL, MVT::i16,
                                      GA->getOffset() + Off,
                                      GA->getTargetFlags());
  return DAG.getTargetConstant(cast<ConstantSDNode>(Sym)->getZExtValue() + Off,
                               DL, MVT::i16);
}

// `Ptr = G + K + X` for a global variable G: one the DBR-relative abs-16
// forms reach (it lives in the bank crt0 pins to DBR, the bank `lda $BE`
// supplies for &G), or a far one, for which the AsmPrinter prints the
// long,x form of the same access.  Either is all in one bank, so the low
// word of X is enough, with globalIndexOperands' care for its sign: a
// signed index may be negative when K is not 0, and programs also read just
// before an array on purpose.  Sym and Idx are the operand and the i16
// index.  Replaces the far-pointer build (`lda #G ; ... lda $BE ; ... sta
// $E0/$E2 ; lda [$E0],y`, ~30 cycles) every `table[i]` used to pay.
//
// P = Base + X comes as an ISD::ADD, or once LowerI32Bin has run as
// REG_SEQUENCE(ADDC(BaseLo, XLo), ADDE(BaseHi, XHi, carry)).
static bool matchGlobalIndex(SelectionDAG &DAG, const SDLoc &DL, SDValue Ptr,
                             const MachineMemOperand *MMO, SDValue &Sym,
                             SDValue &Idx) {
  static const bool Disabled = getenv("W65816_DISABLE_GLOBAL_INDEX");
  if (Disabled || Ptr.getValueType() != MVT::i32 || !MMO)
    return false;
  const Value *IRPtr = MMO->getValue();
  if (!IRPtr)
    return false;
  SDValue P = Ptr;
  SDValue B;
  uint16_t Off = 0;
  int64_t K = 0;
  if (peelPtr32Offset(DAG, DL, P, B, Off)) {
    P = B;
    K = Off;
  }
  // Candidate splits: {base, i32 index or null, index low word, high word}.
  struct Split {
    SDValue Base, X, XLo, XHi;
  };
  SmallVector<Split, 2> Splits;
  if (P.getOpcode() == ISD::ADD) {
    for (unsigned I = 0; I < 2; ++I)
      Splits.push_back({P.getOperand(I), P.getOperand(1 - I), SDValue(),
                        SDValue()});
  } else {
    SDValue Lo = lookThroughRegSeq(P, llvm::sub_lo);
    SDValue Hi = lookThroughRegSeq(P, llvm::sub_hi);
    if (!Lo || !Hi || Lo.getOpcode() != ISD::ADDC ||
        Hi.getOpcode() != ISD::ADDE || Hi.getOperand(2) != Lo.getValue(1))
      return false;
    // The combiner orders the operands of each half on its own, so the base's
    // halves need not be on the same side; globalBaseOf takes the right pair.
    for (unsigned I = 0; I < 2; ++I)
      for (unsigned J = 0; J < 2; ++J)
        Splits.push_back({buildWide32(DAG, DL, Lo.getOperand(I),
                                      Hi.getOperand(J)),
                          SDValue(), Lo.getOperand(1 - I),
                          Hi.getOperand(1 - J)});
  }
  for (const Split &Sp : Splits) {
    SDValue BaseSide = Sp.Base;
    int64_t KB = K;
    if (peelPtr32Offset(DAG, DL, BaseSide, B, Off)) {
      BaseSide = B;
      KB += Off;
    }
    const GlobalAddressSDNode *GA = globalBaseOf(BaseSide);
    if (!GA)
      continue;
    auto *GV = dyn_cast<GlobalVariable>(GA->getGlobal());
    if (!GV || GV->isThreadLocal() || GV->getAddressSpace() != 0 ||
        !GV->getValueType()->isSized())
      return false;
    uint64_t Size = DAG.getDataLayout().getTypeAllocSize(GV->getValueType());
    int64_t K0 = KB + GA->getOffset();
    if (Size == 0 || Size > 0x10000u)
      return false;
    if (getUnderlyingObject(IRPtr) != GV)
      return false;
    SDValue XLo = Sp.X ? lowWord(DAG, DL, Sp.X) : Sp.XLo;
    XLo = lookThroughExtract(XLo);
    SDValue Sign = Sp.X ? Sp.X : lookThroughExtract(Sp.XHi);
    bool NonNeg = DAG.computeKnownBits(Sign).isNonNegative();
    globalIndexOperands(DAG, DL, GV, K0, XLo, NonNeg, Sym, Idx);
    return true;
  }
  return false;
}

// The same for a pointer already lowered to REG_SEQUENCE(ADDC(Wrapper(sym),
// XLo), ADDE(bank, XHi, carry)) of which the IR gives no bound.
static bool matchWrapperIndex(SelectionDAG &DAG, const SDLoc &DL, SDValue Ptr,
                              SDValue &Sym, SDValue &Idx) {
  SDValue Lo = lookThroughRegSeq(Ptr, llvm::sub_lo);
  SDValue Hi = lookThroughRegSeq(Ptr, llvm::sub_hi);
  if (!Lo || !Hi || Lo.getOpcode() != ISD::ADDC ||
      Hi.getOpcode() != ISD::ADDE || Hi.getOperand(2) != Lo.getValue(1))
    return false;
  for (unsigned I = 0; I < 2; ++I) {
    SDValue Base = lookThroughExtract(Lo.getOperand(I));
    if (Base.getOpcode() != W65816ISD::Wrapper)
      continue;
    auto *GA = dyn_cast<GlobalAddressSDNode>(Base.getOperand(0));
    if (!GA)
      continue;
    SDValue X = lookThroughExtract(Lo.getOperand(1 - I));
    if (X.getValueType() != MVT::i16)
      return false;
    // The combiner orders the operands of each half on its own: the index's
    // high word is the one that is not G's bank.
    bool NonNeg = false;
    for (unsigned J = 0; J < 2; ++J)
      if (lookThroughExtract(Hi.getOperand(J)).getOpcode() ==
          W65816ISD::WrapperBank)
        NonNeg = DAG.computeKnownBits(lookThroughExtract(Hi.getOperand(1 - J)))
                     .isNonNegative();
    globalIndexOperands(DAG, DL, GA->getGlobal(), GA->getOffset(), X, NonNeg,
                        Sym, Idx);
    return true;
  }
  return false;
}

// `lda Sym,x` (Opc LDA_AbsX, or LDA8absX for a volatile byte) with
// X = Idx: the i16 value read out of A, its chain as value 1.
static SDValue emitGlobalIndexLoad(SelectionDAG &DAG, const SDLoc &DL,
                                   SDValue Chain, SDValue Sym, SDValue Idx,
                                   unsigned Opc) {
  SDValue ToX = DAG.getCopyToReg(Chain, DL, W65816::X, Idx, SDValue());
  SDNode *Lda = DAG.getMachineNode(Opc, DL,
                                   DAG.getVTList(MVT::Other, MVT::Glue),
                                   {Sym, ToX, ToX.getValue(1)});
  return DAG.getCopyFromReg(SDValue(Lda, 0), DL, W65816::A, MVT::i16,
                            SDValue(Lda, 1));
}

// `sta Sym,x` (Opc STA_AbsX, or STA8absX for a byte) of the i16 Val with
// X = Idx; returns the chain.
static SDValue emitGlobalIndexStore(SelectionDAG &DAG, const SDLoc &DL,
                                    SDValue Chain, SDValue Val, SDValue Sym,
                                    SDValue Idx, unsigned Opc) {
  SDValue ToX = DAG.getCopyToReg(Chain, DL, W65816::X, Idx, SDValue());
  SDValue ToA = DAG.getCopyToReg(ToX, DL, W65816::A, Val, ToX.getValue(1));
  SDNode *Sta = DAG.getMachineNode(Opc, DL,
                                   DAG.getVTList(MVT::Other, MVT::Glue),
                                   {Sym, ToA, ToA.getValue(1)});
  return SDValue(Sta, 0);
}

// ptr32 foundation hook.  In ptr16 mode (PointerWidth=16, current
// default) addresses are i16 and we return SDValue() so the legalizer
// keeps the load and the existing LDAptr / STAptr selection patterns
// match.  In ptr32 mode addresses are i32 and we wrap the load in
// W65816ISD::LD_PTR via getMemIntrinsicNode so the [dp],Y inserter
// can take the bank byte from sub_hi instead of forcing 0.
//
// Byte loads (zextload, anyext, true i8) keep going through the i16
// LDA + AND #$FF idiom — same trick the existing LDAptr uses; for
// ptr32 mode the load is still 16 bits, just bank-explicit.
SDValue W65816TargetLowering::LowerLoad(SDValue Op,
                                        SelectionDAG &DAG) const {
  LoadSDNode *Ld = cast<LoadSDNode>(Op);
  SDValue Chain = Ld->getChain();
  SDValue Ptr   = Ld->getBasePtr();
  EVT VT = Op.getValueType();
  SDLoc DL(Op);

  // Const-int address: leave the SDAG alone so the tablegen pattern
  // `(load (iPTR imm))` → LDA8long fires (bank-explicit).  See the
  // mirrored short-circuit at the top of LowerStore.
  if (isa<ConstantSDNode>(Ptr) && (VT == MVT::i8 || VT == MVT::i16))
    return SDValue();

  // i32 LOAD: split into two i16 loads at offsets 0 and 2 then
  // REG_SEQUENCE the halves into a Wide32.  Address may be i16 (stack
  // slot, global) or i32 (ptr32 deref); the recursive ADD handles
  // address arithmetic correctly via LowerI32Bin.
  if (VT == MVT::i32) {
    EVT MemVT = Ld->getMemoryVT();
    // ZEXTLOAD/SEXTLOAD/EXTLOAD from i1 memory — GlobalOpt narrowed a
    // byte global to i1 because every assignment is 0/1.  The under-
    // lying storage is still 1 byte: do ONE byte load, mask to a
    // single bit, then zero/sign-extend to i32.  Splitting into two
    // i16 loads would over-read the global.
    if (MemVT == MVT::i1) {
      SDValue ByteLd = DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i16, Chain,
                                       Ptr, MVT::i8, Ld->getMemOperand());
      SDValue Bit = DAG.getNode(ISD::AND, DL, MVT::i16, ByteLd,
                                DAG.getConstant(1, DL, MVT::i16));
      SDValue Lo, Hi;
      if (Ld->getExtensionType() == ISD::SEXTLOAD) {
        // i1 sign-extend: bit 0 -> -1 (= 0xFFFF in i16) -> {0xFFFF,
        // 0xFFFF} in i32.  bit 0 = 0 -> 0 -> {0, 0}.
        Lo = DAG.getNode(ISD::SUB, DL, MVT::i16,
                         DAG.getConstant(0, DL, MVT::i16), Bit);
        Hi = Lo;
      } else {
        Lo = Bit;
        Hi = DAG.getConstant(0, DL, MVT::i16);
      }
      SDValue Wide = buildWide32(DAG, DL, Lo, Hi);
      return DAG.getMergeValues({Wide, ByteLd.getValue(1)}, DL);
    }
    // An element of a global array: `lda G+K,x` and `lda G+K+2,x`, decided
    // here while the address is still one ADD (the halves are lowered
    // after it).  The four bytes lie inside G, so G+K+2 does too.
    SDValue GSym, GIdx;
    if (MemVT == MVT::i32 &&
        matchGlobalIndex(DAG, DL, Ptr, Ld->getMemOperand(), GSym, GIdx)) {
      SDValue GSymHi = offsetGlobalIndexSym(DAG, DL, GSym, 2);
      SDValue Lo = emitGlobalIndexLoad(DAG, DL, Chain, GSym, GIdx,
                                       W65816::LDA_AbsX);
      SDValue Hi = emitGlobalIndexLoad(DAG, DL, Lo.getValue(1), GSymHi, GIdx,
                                       W65816::LDA_AbsX);
      return DAG.getMergeValues({buildWide32(DAG, DL, Lo, Hi),
                                 Hi.getValue(1)}, DL);
    }
    EVT PtrVT = Ptr.getValueType();
    SDValue Two = DAG.getConstant(2, DL, PtrVT);
    SDValue Ptr2 = DAG.getNode(ISD::ADD, DL, PtrVT, Ptr, Two);
    SDValue Lo = DAG.getLoad(MVT::i16, DL, Chain, Ptr,
                             Ld->getPointerInfo(),
                             Ld->getAlign(),
                             Ld->getMemOperand()->getFlags());
    SDValue Hi = DAG.getLoad(MVT::i16, DL, Chain, Ptr2,
                             Ld->getPointerInfo().getWithOffset(2),
                             Ld->getAlign(),
                             Ld->getMemOperand()->getFlags());
    SDValue NewChain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other,
                                   Lo.getValue(1), Hi.getValue(1));
    SDValue Val = buildWide32(DAG, DL, Lo, Hi);
    return DAG.getMergeValues({Val, NewChain}, DL);
  }

  // Same fold as LowerStore: a Wide32 ptr built from Wrapper +
  // WrapperBank of the same global, OR a raw GlobalAddress, lets us
  // emit an abs-16 (DBR-relative) load (LDA / LDA8abs) instead of
  // the slower [dp],Y indirect-long.  Our globals are in the load
  // segment that crt0 pins to DBR.
  SDValue FoldedLo = foldGlobalAddr(DAG, DL, Ptr);
  if (FoldedLo) {
    EVT MemVT = Ld->getMemoryVT();
    ISD::LoadExtType ExtType = Ld->getExtensionType();
    if (ExtType == ISD::NON_EXTLOAD && MemVT == Op.getValueType()) {
      return DAG.getLoad(Op.getValueType(), DL, Chain, FoldedLo,
                         Ld->getPointerInfo(),
                         Ld->getAlign(),
                         Ld->getMemOperand()->getFlags());
    }
    // i1 memory type comes from GlobalOpt narrowing `short` globals
    // whose only assignments are 0/1.  Treat as i8 load + appropriate
    // mask — the underlying memory is still byte-sized.
    if (MemVT == MVT::i1) {
      SDValue ByteLd = DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i16, Chain,
                                       FoldedLo, MVT::i8,
                                       Ld->getMemOperand());
      SDValue Val = ByteLd;
      if (ExtType == ISD::ZEXTLOAD || ExtType == ISD::EXTLOAD) {
        Val = DAG.getNode(ISD::AND, DL, MVT::i16, ByteLd,
                          DAG.getConstant(1, DL, MVT::i16));
      } else if (ExtType == ISD::SEXTLOAD) {
        // i1 sign-extend: bit 0 -> all bits.  AND #1 then NEG.
        SDValue Bit = DAG.getNode(ISD::AND, DL, MVT::i16, ByteLd,
                                  DAG.getConstant(1, DL, MVT::i16));
        Val = DAG.getNode(ISD::SUB, DL, MVT::i16,
                          DAG.getConstant(0, DL, MVT::i16), Bit);
      }
      if (Op.getValueType() == MVT::i8)
        Val = DAG.getNode(ISD::TRUNCATE, DL, MVT::i8, Val);
      return DAG.getMergeValues({Val, ByteLd.getValue(1)}, DL);
    }
    return DAG.getExtLoad(ExtType, DL, Op.getValueType(), Chain, FoldedLo,
                          MemVT, Ld->getMemOperand());
  }

  // A global indexed by a variable: `lda G+K,x` (see matchGlobalIndex).
  // A byte reads the whole word and masks, as the [dp],Y path does; only
  // a volatile byte keeps its 8-bit access (LDA8absX).
  SDValue GSym, GIdx;
  if (matchGlobalIndex(DAG, DL, Ptr, Ld->getMemOperand(), GSym, GIdx)) {
    EVT MemVT = Ld->getMemoryVT();
    bool Byte = MemVT == MVT::i8 || MemVT == MVT::i1;
    SDValue Val = emitGlobalIndexLoad(
        DAG, DL, Chain, GSym, GIdx,
        Byte && Ld->isVolatile() ? W65816::LDA8absX : W65816::LDA_AbsX);
    SDValue OutChain = Val.getValue(1);
    if (Byte) {
      ISD::LoadExtType ExtType = Ld->getExtensionType();
      if (MemVT == MVT::i1 && ExtType == ISD::SEXTLOAD) {
        SDValue Bit = DAG.getNode(ISD::AND, DL, MVT::i16, Val,
                                  DAG.getConstant(1, DL, MVT::i16));
        Val = DAG.getNode(ISD::SUB, DL, MVT::i16,
                          DAG.getConstant(0, DL, MVT::i16), Bit);
      } else if (MemVT == MVT::i1 || ExtType == ISD::ZEXTLOAD) {
        Val = DAG.getNode(ISD::AND, DL, MVT::i16, Val,
                          DAG.getConstant(MemVT == MVT::i1 ? 1 : 0xFF, DL,
                                          MVT::i16));
      } else if (ExtType == ISD::SEXTLOAD) {
        Val = DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i16, Val,
                          DAG.getValueType(MVT::i8));
      }
    }
    if (VT == MVT::i8)
      Val = DAG.getNode(ISD::TRUNCATE, DL, MVT::i8, Val);
    return DAG.getMergeValues({Val, OutChain}, DL);
  }

  // ptr16 mode: address is i16, let the default selection handle it.
  if (Ptr.getValueType() != MVT::i32)
    return SDValue();

  EVT MemVT = Ld->getMemoryVT();
  // Widen i1 memVT to i8 (single-byte storage).  getMemIntrinsicNode
  // asserts memvt must be supported; i1 isn't.
  if (MemVT == MVT::i1) MemVT = MVT::i8;
  SDVTList VTs = DAG.getVTList(MVT::i16, MVT::Other);
  // Peel a constant offset from Ptr and route through LD_PTR_OFF — folds
  // `(ptr + K)` into the Y-register of the `[E0],Y` deref, saving the i32
  // ADD's CLC/ADC carry chain (~3 instr per access).  Mirrors the
  // LowerStore ST_PTR_OFF / STB_PTR_OFF peel; the `[dp],Y` inserter and
  // the W65816ldPtrOff tablegen pattern already handle the result.
  // See feedback_ptr32_deref_fold_layer1_mi.md.
  SDValue LdNode;
  SDValue Base; uint16_t Off = 0;
  SDValue Idx;
  if (peelPtr32Index(DAG, DL, Ptr, Base, Idx, Off)) {
    SDValue OffN = DAG.getTargetConstant(Off, DL, MVT::i16);
    SDValue OpsIdx[] = { Chain, Base, Idx, OffN };
    LdNode = DAG.getMemIntrinsicNode(W65816ISD::LD_PTR_IDX, DL, VTs, OpsIdx,
                                     MemVT, Ld->getMemOperand());
  } else if (peelPtr32Offset(DAG, DL, Ptr, Base, Off)) {
    SDValue OffN = DAG.getTargetConstant(Off, DL, MVT::i16);
    SDValue OpsOff[] = { Chain, Base, OffN };
    LdNode = DAG.getMemIntrinsicNode(W65816ISD::LD_PTR_OFF, DL, VTs, OpsOff,
                                     MemVT, Ld->getMemOperand());
  } else {
    SDValue Ops[] = { Chain, Ptr };
    LdNode = DAG.getMemIntrinsicNode(W65816ISD::LD_PTR, DL, VTs, Ops,
                                     MemVT, Ld->getMemOperand());
  }
  SDValue Val = LdNode;
  // Byte memory access: mask the high byte for zextload, leave anyext.
  // i1 memVT was widened to i8 above; the mask path is the same.
  if (MemVT == MVT::i8) {
    EVT OrigMemVT = Ld->getMemoryVT();
    SDValue MaskC = DAG.getConstant(OrigMemVT == MVT::i1 ? 1 : 0xFF,
                                    DL, MVT::i16);
    if (Ld->getExtensionType() == ISD::ZEXTLOAD ||
        (OrigMemVT == MVT::i1 && Ld->getExtensionType() == ISD::EXTLOAD))
      Val = DAG.getNode(ISD::AND, DL, MVT::i16, Val, MaskC);
    else if (Ld->getExtensionType() == ISD::SEXTLOAD)
      Val = DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i16, Val,
                        DAG.getValueType(MVT::i8));
  }
  // Narrow back to i8 if the consumer wanted i8.
  if (VT == MVT::i8)
    Val = DAG.getNode(ISD::TRUNCATE, DL, MVT::i8, Val);
  return DAG.getMergeValues({Val, LdNode.getValue(1)}, DL);
}

// ZERO/SIGN/ANY_EXTEND i8/i16 -> i32: build a Wide32 from the i16
// payload and a 0 / sign-fill / undef high half.
SDValue W65816TargetLowering::LowerExtend(SDValue Op,
                                          SelectionDAG &DAG) const {
  SDLoc DL(Op);
  if (Op.getValueType() != MVT::i32)
    return SDValue();
  SDValue X = Op.getOperand(0);
  // Promote i8 inputs to i16 first via the same opcode.
  if (X.getValueType() == MVT::i8)
    X = DAG.getNode(Op.getOpcode(), DL, MVT::i16, X);
  SDValue Lo = X;
  SDValue Hi;
  if (Op.getOpcode() == ISD::ZERO_EXTEND) {
    Hi = DAG.getConstant(0, DL, MVT::i16);
  } else if (Op.getOpcode() == ISD::SIGN_EXTEND) {
    // Sign-fill via SRA #15 — uses our SRA15A pattern (4 insns) and
    // stays i16-typed in both LHS and RHS, dodging the combiner's
    // shift-amount-promote when ptr32 makes pointer-typed shift
    // amounts i32.
    Hi = DAG.getNode(ISD::SRA, DL, MVT::i16, Lo,
                     DAG.getConstant(15, DL, MVT::i16));
  } else {
    Hi = DAG.getUNDEF(MVT::i16);
  }
  return buildWide32(DAG, DL, Lo, Hi);
}

// SIGN_EXTEND_INREG i32 with inner type i1/i8/i16: sign-extend the low
// N bits of an i32 input to fill all 32 bits.  The legalizer leaves
// this op alone when i32 is legal — but no tablegen pattern matches
// the i32 form, so without this Custom hook isel aborts with
// "Cannot select: sign_extend_inreg ... ValueType:i1" on shapes like
// `-(crc & 1ul)` in CRC32 loops.
//
// Strategy: for inner VT V (= i1 / i8 / i16), the low half's
// `sext_inreg` (already pattern-matched at i16) produces the signed
// i16 value — then sign-fill the high half via SRA #15 of the lo
// result.
SDValue W65816TargetLowering::LowerSignExtendInReg(SDValue Op,
                                                   SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue X = Op.getOperand(0);
  EVT InnerVT = cast<VTSDNode>(Op.getOperand(1))->getVT();
  EVT ResVT = Op.getValueType();

  // i16 result: replicate the existing tablegen patterns.  We MUST
  // handle this case rather than returning SDValue(), because
  // setOperationAction's Custom-returns-SDValue() falls through to
  // default Expand (= SRA/SHL chain), not to tablegen pattern match.
  // The two existing patterns are:
  //   (sext_inreg Acc16:$src, i1)  ->  NEGA16 (AND $src, 1)
  //   (sext_inreg Acc16:$src, i8)  ->  ((src & 0xFF) ^ 0x80) - 0x80
  // Reproduce them at the SDAG level so the legalizer's Custom
  // dispatch returns a fully-lowered tree.
  if (ResVT == MVT::i16) {
    if (InnerVT == MVT::i1) {
      SDValue Bit = DAG.getNode(ISD::AND, DL, MVT::i16, X,
                                DAG.getConstant(1, DL, MVT::i16));
      return DAG.getNode(ISD::SUB, DL, MVT::i16,
                         DAG.getConstant(0, DL, MVT::i16), Bit);
    }
    if (InnerVT == MVT::i8) {
      SDValue Masked = DAG.getNode(ISD::AND, DL, MVT::i16, X,
                                   DAG.getConstant(0xFF, DL, MVT::i16));
      SDValue Xored = DAG.getNode(ISD::XOR, DL, MVT::i16, Masked,
                                  DAG.getConstant(0x80, DL, MVT::i16));
      return DAG.getNode(ISD::SUB, DL, MVT::i16, Xored,
                         DAG.getConstant(0x80, DL, MVT::i16));
    }
    // inner i16 = no-op.
    return X;
  }

  if (ResVT != MVT::i32)
    return SDValue();

  // i32 result: project the input's low half (X is i32 Wide32 here),
  // apply the inner-VT sext on the i16 low half, sign-fill the hi.
  SDValue Lo = extractWide32Lo(DAG, DL, X);
  if (InnerVT != MVT::i16) {
    Lo = DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i16, Lo,
                     DAG.getValueType(InnerVT));
  }
  // Sign-fill the hi half via SRA #15 — same idiom LowerExtend uses for
  // SIGN_EXTEND i16 -> i32.
  SDValue Hi = DAG.getNode(ISD::SRA, DL, MVT::i16, Lo,
                           DAG.getConstant(15, DL, MVT::i16));
  return buildWide32(DAG, DL, Lo, Hi);
}


// TRUNCATE i32 -> i16: project sub_lo.
SDValue W65816TargetLowering::LowerTruncate(SDValue Op,
                                            SelectionDAG &DAG) const {
  SDLoc DL(Op);
  if (Op.getOperand(0).getValueType() != MVT::i32)
    return SDValue();
  if (Op.getValueType() == MVT::i16)
    return extractWide32Lo(DAG, DL, Op.getOperand(0));
  if (Op.getValueType() == MVT::i8) {
    // i32 -> i16 -> i8.  The i8 trunc pattern is COPY_TO_REGCLASS at MC
    // level; the i16 sub_lo extract is the work.
    SDValue Lo16 = extractWide32Lo(DAG, DL, Op.getOperand(0));
    return DAG.getNode(ISD::TRUNCATE, DL, MVT::i8, Lo16);
  }
  return SDValue();
}

// i32 Constant: split into two i16 constants and REG_SEQUENCE.
SDValue W65816TargetLowering::LowerI32Constant(SDValue Op,
                                               SelectionDAG &DAG) const {
  SDLoc DL(Op);
  if (Op.getValueType() != MVT::i32) return SDValue();
  uint64_t V = cast<ConstantSDNode>(Op)->getZExtValue();
  SDValue Lo = DAG.getConstant(V & 0xFFFFu, DL, MVT::i16);
  SDValue Hi = DAG.getConstant((V >> 16) & 0xFFFFu, DL, MVT::i16);
  return buildWide32(DAG, DL, Lo, Hi);
}

// ADD/SUB/AND/OR/XOR i32 -> per-half i16 op.  ADDC/ADDE chain for ADD,
// SUBC/SUBE for SUB.  AND/OR/XOR are independent halves.
SDValue W65816TargetLowering::LowerI32Bin(SDValue Op,
                                          SelectionDAG &DAG) const {
  SDLoc DL(Op);
  if (Op.getValueType() != MVT::i32)
    return SDValue();
  SDValue L = Op.getOperand(0);
  SDValue R = Op.getOperand(1);
  SDValue LL = extractWide32Lo(DAG, DL, L);
  SDValue LH = extractWide32Hi(DAG, DL, L);
  SDValue RL = extractWide32Lo(DAG, DL, R);
  SDValue RH = extractWide32Hi(DAG, DL, R);
  // A high half known to be zero is the constant: `adc #0`, not an ADC of
  // a register (or a stack slot) holding a materialized zero.  A
  // zero-extending load, lowered after this add, otherwise reaches here
  // as a node whose high half is only an extract_subreg.
  auto zeroHigh = [&](SDValue V, SDValue &H) {
    if (!isa<ConstantSDNode>(H) &&
        DAG.computeKnownBits(V).countMinLeadingZeros() >= 16)
      H = DAG.getConstant(0, DL, MVT::i16);
  };
  zeroHigh(L, LH);
  zeroHigh(R, RH);
  SDValue Lo, Hi;
  switch (Op.getOpcode()) {
  case ISD::AND:
    Lo = DAG.getNode(ISD::AND, DL, MVT::i16, LL, RL);
    Hi = DAG.getNode(ISD::AND, DL, MVT::i16, LH, RH);
    break;
  case ISD::OR:
    Lo = DAG.getNode(ISD::OR, DL, MVT::i16, LL, RL);
    Hi = DAG.getNode(ISD::OR, DL, MVT::i16, LH, RH);
    break;
  case ISD::XOR:
    Lo = DAG.getNode(ISD::XOR, DL, MVT::i16, LL, RL);
    Hi = DAG.getNode(ISD::XOR, DL, MVT::i16, LH, RH);
    break;
  case ISD::ADD: {
    SDVTList VTs = DAG.getVTList(MVT::i16, MVT::Glue);
    SDValue Lo2 = DAG.getNode(ISD::ADDC, DL, VTs, LL, RL);
    Lo = Lo2.getValue(0);
    SDValue Carry = Lo2.getValue(1);
    Hi = DAG.getNode(ISD::ADDE, DL, VTs, LH, RH, Carry).getValue(0);
    break;
  }
  case ISD::SUB: {
    SDVTList VTs = DAG.getVTList(MVT::i16, MVT::Glue);
    SDValue Lo2 = DAG.getNode(ISD::SUBC, DL, VTs, LL, RL);
    Lo = Lo2.getValue(0);
    SDValue Borrow = Lo2.getValue(1);
    Hi = DAG.getNode(ISD::SUBE, DL, VTs, LH, RH, Borrow).getValue(0);
    break;
  }
  default:
    return SDValue();
  }
  return buildWide32(DAG, DL, Lo, Hi);
}

// Store companion to LowerLoad.  For i32 addresses, dispatch to the
// 16-bit ST_PTR or the byte-truncating STB_PTR target node based on
// MemoryVT.  For i16 addresses (ptr16 mode), bail out and let the
// existing STAptr / STBptr patterns match.
SDValue W65816TargetLowering::LowerStore(SDValue Op,
                                         SelectionDAG &DAG) const {
  StoreSDNode *St = cast<StoreSDNode>(Op);
  SDValue Chain = St->getChain();
  SDValue Val   = St->getValue();
  SDValue Ptr   = St->getBasePtr();
  EVT MemVT = St->getMemoryVT();
  SDLoc DL(Op);

  // Const-int address (`*(volatile uint8*)0xC035 = v`): leave the SDAG
  // alone so the tablegen pattern `(store Acc8, (iPTR imm))` →
  // STA8long fires.  Without this short-circuit the i32-pointer code
  // below promotes the constant address into a Wide32 register pair
  // and routes through STBptr32 ([dp],Y), which is 16 B / 30 cyc and
  // (worse) bank-tracks DBR.
  if (isa<ConstantSDNode>(Ptr))
    return SDValue();

  // i32 STORE: split into two halves.  Critical: the per-half stores
  // MUST go through the target-specific W65816ISD::ST_PTR node and not
  // through plain ISD::STORE, otherwise the SDAG combiner's
  // MergeConsecutiveStores re-combines them into a single i32 store
  // that re-enters LowerStore — infinite loop, OOM in the combiner.
  // For i16 ptrs (legacy ptr16), fall back to ISD::STORE; the regular
  // store-merger doesn't trip there because address splitting via
  // ISD::ADD on i16 doesn't itself fan out into ptr-pair operations.
  if (Val.getValueType() == MVT::i32) {
    SDValue Lo = extractWide32Lo(DAG, DL, Val);
    SDValue Hi = extractWide32Hi(DAG, DL, Val);
    EVT PtrVT = Ptr.getValueType();
    // ptr32 const-i32-addr fast path: `*(uint32_t*)0x5000 = v` should
    // lower to two STAabs (DBR-relative, 5 cyc each) instead of two
    // [dp],Y stores via ST_PTR.  Detect Wide32-zero-hi Constant ptr,
    // emit two i16 stores at TargetConstant:i32 addrs.  TargetConstant
    // (not Constant) so LowerI32Constant doesn't re-fire and recreate
    // the REG_SEQUENCE.  The STAabs timm pattern matches.
    if (PtrVT == MVT::i32 && Ptr.getNode()->isMachineOpcode() &&
        Ptr.getMachineOpcode() == TargetOpcode::REG_SEQUENCE) {
      SDValue PtrLo, PtrHi;
      for (unsigned i = 1; i + 1 < Ptr.getNumOperands(); i += 2) {
        if (auto *CIdx = dyn_cast<ConstantSDNode>(Ptr.getOperand(i + 1))) {
          if (CIdx->getZExtValue() == llvm::sub_lo) PtrLo = Ptr.getOperand(i);
          else if (CIdx->getZExtValue() == llvm::sub_hi) PtrHi = Ptr.getOperand(i);
        }
      }
      auto *PtrHiC = dyn_cast_or_null<ConstantSDNode>(PtrHi);
      auto *PtrLoC = dyn_cast_or_null<ConstantSDNode>(PtrLo);
      if (PtrLoC && PtrHiC && PtrHiC->getZExtValue() == 0) {
        uint64_t Base = PtrLoC->getZExtValue() & 0xFFFF;
        SDValue PLo = DAG.getTargetConstant(Base, DL, MVT::i32);
        SDValue PHi = DAG.getTargetConstant((Base + 2) & 0xFFFF, DL, MVT::i32);
        SDValue StLo = DAG.getStore(Chain, DL, Lo, PLo,
                                    St->getPointerInfo(),
                                    St->getAlign(),
                                    St->getMemOperand()->getFlags());
        SDValue StHi = DAG.getStore(StLo, DL, Hi, PHi,
                                    St->getPointerInfo().getWithOffset(2),
                                    St->getAlign(),
                                    St->getMemOperand()->getFlags());
        return StHi;
      }
    }
    // A global's halves are two abs-16 stores, as its loads are two
    // abs-16 loads.  Through ST_PTR they were two far-pointer stores,
    // each staging `#g` and the program bank from $BE into $E0 / $E2
    // first (~12x the cycles).  Plain i16 stores are safe here since
    // canMergeStoresTo caps store merging at i16.
    SDValue GLo = foldGlobalAddr(DAG, DL, Ptr);
    SDValue GHi = foldGlobalAddr(DAG, DL, Ptr, 2);
    if (GLo && GHi) {
      MachineMemOperand::Flags Fl = St->getMemOperand()->getFlags();
      SDValue StLo = DAG.getStore(Chain, DL, Lo, GLo, St->getPointerInfo(),
                                  St->getAlign(), Fl);
      return DAG.getStore(StLo, DL, Hi, GHi,
                          St->getPointerInfo().getWithOffset(2),
                          commonAlignment(St->getAlign(), 2), Fl);
    }
    // An element of a global array: two `sta G+K,x` / `sta G+K+2,x`.
    // The four bytes lie inside G (matchGlobalIndex), so G+K+2 does too.
    SDValue GSym, GIdx;
    if (matchGlobalIndex(DAG, DL, Ptr, St->getMemOperand(), GSym, GIdx)) {
      SDValue GSymHi = offsetGlobalIndexSym(DAG, DL, GSym, 2);
      SDValue StLo = emitGlobalIndexStore(DAG, DL, Chain, Lo, GSym, GIdx,
                                          W65816::STA_AbsX);
      return emitGlobalIndexStore(DAG, DL, StLo, Hi, GSymHi, GIdx,
                                  W65816::STA_AbsX);
    }
    SDValue Two = DAG.getConstant(2, DL, PtrVT);
    SDValue Ptr2 = DAG.getNode(ISD::ADD, DL, PtrVT, Ptr, Two);
    if (PtrVT == MVT::i32) {
      // ptr32 path — emit two W65816ISD::ST_PTR target nodes, sequentially
      // chained.  The combiner cannot merge target-opaque MemIntrinsic
      // stores.  Both halves address the peeled base with the offset in
      // Y (ST_PTR_OFF), as an i16 store does: the high half's `p + 2`
      // (or `p + K + 2`) otherwise costs an i32 add and a staging of its
      // result.
      SDVTList VTs = DAG.getVTList(MVT::Other);
      SDValue Base = Ptr;
      uint16_t Off = 0;
      if (!peelPtr32Offset(DAG, DL, Ptr, Base, Off))
        Base = Ptr;
      MachineMemOperand *MMOHi = DAG.getMachineFunction().getMachineMemOperand(
          St->getMemOperand(), 2, 2);
      auto storeHalf = [&](SDValue Ch, SDValue V, uint32_t K,
                           MachineMemOperand *MMO) {
        if (K == 0) {
          SDValue Ops[] = { Ch, V, Base };
          return DAG.getMemIntrinsicNode(W65816ISD::ST_PTR, DL, VTs, Ops,
                                         MVT::i16, MMO);
        }
        SDValue Ops[] = { Ch, V, Base,
                          DAG.getTargetConstant(K, DL, MVT::i16) };
        return DAG.getMemIntrinsicNode(W65816ISD::ST_PTR_OFF, DL, VTs, Ops,
                                       MVT::i16, MMO);
      };
      if (uint32_t(Off) + 2u <= 0xFFFFu) {
        SDValue StLo = storeHalf(Chain, Lo, Off, St->getMemOperand());
        return storeHalf(StLo, Hi, uint32_t(Off) + 2u, MMOHi);
      }
      SDValue OpsLo[] = { Chain, Lo, Ptr };
      SDValue StLo = DAG.getMemIntrinsicNode(
          W65816ISD::ST_PTR, DL, VTs, OpsLo, MVT::i16,
          St->getMemOperand());
      SDValue OpsHi[] = { StLo, Hi, Ptr2 };
      SDValue StHi = DAG.getMemIntrinsicNode(
          W65816ISD::ST_PTR, DL, VTs, OpsHi, MVT::i16, MMOHi);
      return StHi;
    }
    // ptr16 path — emit two regular i16 stores serially chained so the
    // store-merger sees them as a 4-byte sequence (which it will likely
    // leave alone since the resulting i32 store has no legal target
    // pattern in ptr16 mode anyway).
    SDValue StLo = DAG.getStore(Chain, DL, Lo, Ptr,
                                St->getPointerInfo(),
                                St->getAlign(),
                                St->getMemOperand()->getFlags());
    SDValue StHi = DAG.getStore(StLo, DL, Hi, Ptr2,
                                St->getPointerInfo().getWithOffset(2),
                                St->getAlign(),
                                St->getMemOperand()->getFlags());
    return StHi;
  }

  // Optimization: if the store goes through a global address (raw
  // GlobalAddress/ExternalSymbol, or a Wide32 built from Wrapper +
  // WrapperBank of the same symbol), lower to a plain i16/i8 store
  // through a single Wrapper@symbol so the tablegen pattern
  //   (store Acc8/Acc16, (W65816Wrapper tglobaladdr:$g))
  // selects STA8abs / STAabs (DBR-relative).  Our globals live in
  // the load segment that crt0 pins to DBR, so abs-16 reaches them.
  // This avoids the 14-byte [dp],y indirect-long path AND re-enables
  // the STZ peephole that the indirect path defeats.
  SDValue FoldedLo = foldGlobalAddr(DAG, DL, Ptr);
  if (FoldedLo) {
    // Preserve memVT — original may be a truncating store (e.g.,
    // i16 value into i8 memory).  getStore picks memVT from Val's
    // type, which can mismatch the original MachineMemOperand size.
    if (MemVT == Val.getValueType()) {
      return DAG.getStore(Chain, DL, Val, FoldedLo,
                          St->getPointerInfo(), St->getAlign(),
                          St->getMemOperand()->getFlags());
    }
    return DAG.getTruncStore(Chain, DL, Val, FoldedLo, MemVT,
                             St->getMemOperand());
  }

  // A global indexed by a variable: `sta G+K,x` (see matchGlobalIndex).
  SDValue GSym, GIdx;
  if ((MemVT == MVT::i8 || MemVT == MVT::i16) &&
      matchGlobalIndex(DAG, DL, Ptr, St->getMemOperand(), GSym, GIdx)) {
    if (Val.getValueType() == MVT::i8)
      Val = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i16, Val);
    return emitGlobalIndexStore(DAG, DL, Chain, Val, GSym, GIdx,
                                MemVT == MVT::i8 ? W65816::STA8absX
                                                 : W65816::STA_AbsX);
  }

  // No i32 ptr → nothing for us to do; let the default ISD::STORE
  // path handle it.  (Also avoids accidentally wrapping an i16 ptr
  // store into ST_PTR below, whose ptr operand must be i32.)
  if (Ptr.getValueType() != MVT::i32)
    return SDValue();

  // The pseudos take Acc16 (i16) as the value half; the SEP/REP wrap
  // around STBptr32 narrows in memory.  Promote i8 values to i16 with
  // ANY_EXTEND — the inserter only writes one byte, so the high half
  // is don't-care.
  if (Val.getValueType() == MVT::i8)
    Val = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i16, Val);

  SDVTList VTs = DAG.getVTList(MVT::Other);
  SDValue Base; uint16_t Off = 0;
  SDValue Idx;
  if (peelPtr32Index(DAG, DL, Ptr, Base, Idx, Off)) {
    unsigned IdxOpc = (MemVT == MVT::i8) ? unsigned(W65816ISD::STB_PTR_IDX)
                                         : unsigned(W65816ISD::ST_PTR_IDX);
    SDValue OffN = DAG.getTargetConstant(Off, DL, MVT::i16);
    SDValue OpsIdx[] = { Chain, Val, Base, Idx, OffN };
    return DAG.getMemIntrinsicNode(IdxOpc, DL, VTs, OpsIdx, MemVT,
                                   St->getMemOperand());
  }
  if (peelPtr32Offset(DAG, DL, Ptr, Base, Off)) {
    unsigned OffOpc = (MemVT == MVT::i8) ? unsigned(W65816ISD::STB_PTR_OFF)
                                         : unsigned(W65816ISD::ST_PTR_OFF);
    SDValue OffN = DAG.getTargetConstant(Off, DL, MVT::i16);
    SDValue OpsOff[] = { Chain, Val, Base, OffN };
    return DAG.getMemIntrinsicNode(OffOpc, DL, VTs, OpsOff, MemVT,
                                   St->getMemOperand());
  }
  unsigned NodeOpc = (MemVT == MVT::i8) ? unsigned(W65816ISD::STB_PTR)
                                        : unsigned(W65816ISD::ST_PTR);
  SDValue Ops[] = { Chain, Val, Ptr };
  return DAG.getMemIntrinsicNode(NodeOpc, DL, VTs, Ops, MemVT,
                                 St->getMemOperand());
}

// VAARG: load *ap, advance ap by sizeof(VT).  Unlike the default
// expansion, we do NOT align ap to the type's preferred alignment —
// caller-pushed varargs land at byte-granular addresses (PHA from an
// odd S leaves the low byte at S+1 which is even, but our prologue's
// TSC-sequence can produce odd S, etc.).  Aligning ap would skip the
// pushed value's low byte.
static SDValue LowerVAARG(SDValue Op, SelectionDAG &DAG) {
  SDLoc DL(Op);
  SDValue Chain   = Op.getOperand(0);
  SDValue VAListPtr = Op.getOperand(1);
  EVT VT = Op.getValueType();
  // ap (va_list) is `char *` on this target — i16 under ptr16, i32
  // under ptr32.  Load and store it at PtrVT so we don't truncate and
  // lose the high half (under ptr32, hi=0 so the truncation read garbage
  // back, then the i16 store wrote i16 over the lo half but left an
  // unrelated value in the hi — silent miscompile of every variadic
  // call on ptr32).
  EVT PtrVT = VAListPtr.getValueType();
  SDValue Ap = DAG.getLoad(PtrVT, DL, Chain, VAListPtr,
                            MachinePointerInfo());
  Chain = Ap.getValue(1);
  // For the actual data deref: under ptr16 we route i16 through
  // VAARG_LOAD (bank-0-explicit `[dp],Y`).  Under ptr32, ap is already
  // a Wide32 ptr with hi=0 (caller set up the va_list to point into the
  // call-frame stack-args region, bank 0); a regular load through that
  // pointer routes to LDAptr32 / STBptr32 which already deref bank-0.
  SDValue Val;
  if (VT == MVT::i16 && PtrVT == MVT::i16) {
    SDVTList VTs = DAG.getVTList(MVT::i16, MVT::Other);
    Val = DAG.getNode(W65816ISD::VAARG_LOAD, DL, VTs, Chain, Ap);
    Chain = Val.getValue(1);
  } else {
    Val = DAG.getLoad(VT, DL, Chain, Ap, MachinePointerInfo());
    Chain = Val.getValue(1);
  }
  // ap += sizeof(VT) (rounded up to whole bytes).
  unsigned Size = (VT.getSizeInBits() + 7) / 8;
  SDValue NewAp = DAG.getNode(ISD::ADD, DL, PtrVT, Ap,
                               DAG.getConstant(Size, DL, PtrVT));
  Chain = DAG.getStore(Chain, DL, NewAp, VAListPtr, MachinePointerInfo());
  return DAG.getMergeValues({Val, Chain}, DL);
}

// VASTART: store the address of the first vararg slot (recorded by
// LowerFormalArguments via VarArgsFrameIndex) to the va_list pointer.
// va_list is just `i16 *next` here — minimum implementation.
static SDValue LowerVASTART(SDValue Op, SelectionDAG &DAG,
                            const W65816TargetLowering &TLI) {
  MachineFunction &MF = DAG.getMachineFunction();
  auto *FuncInfo = MF.getInfo<W65816MachineFunctionInfo>();
  SDLoc DL(Op);
  // FrameIndex must be at PtrVT (i16 under ptr16, i32 under ptr32) so
  // the subsequent store writes the full pointer width.  Under ptr32
  // the i32 FI lowers via the i32 pointer-store path; the high half
  // is implicitly 0 (stack is bank 0) and stored alongside the lo.
  EVT PtrVT = TLI.getPointerTy(DAG.getDataLayout());
  SDValue VAFI = DAG.getFrameIndex(FuncInfo->getVarArgsFrameIndex(),
                                   PtrVT);
  SDValue Chain = Op.getOperand(0);
  SDValue VAListPtr = Op.getOperand(1);
  const Value *SV = cast<SrcValueSDNode>(Op.getOperand(2))->getValue();
  return DAG.getStore(Chain, DL, VAFI, VAListPtr, MachinePointerInfo(SV));
}

// A call that can return twice (setjmp) clobbers IMG8..IMG15 as well.
// The longjmp that returns through it skips the returns of every function
// it unwinds, and with them the restores that keep those words for each
// caller (W65816ImgCalleeSave, the swaps of W65816StackRelToImg's IMG8..15
// homes): they come back holding whatever the deepest of them left.  So no
// value of this function lives in them across the call, and
// W65816ImgCalleeSave, seeing the defs, keeps all eight for its caller.
void W65816TargetLowering::AdjustInstrPostInstrSelection(MachineInstr &MI,
                                                         SDNode *Node) const {
  if (!MI.isCall() || MI.getNumOperands() == 0)
    return;
  const MachineOperand &Callee = MI.getOperand(0);
  bool Twice = false;
  if (Callee.isGlobal()) {
    if (const auto *F = dyn_cast<Function>(Callee.getGlobal()))
      Twice = F->hasFnAttribute(Attribute::ReturnsTwice) ||
              F->getName() == "setjmp" || F->getName() == "_setjmp" ||
              F->getName() == "sigsetjmp";
  } else if (Callee.isSymbol()) {
    StringRef Name = Callee.getSymbolName();
    Twice = Name == "setjmp" || Name == "_setjmp" || Name == "sigsetjmp";
  }
  if (!Twice)
    return;
  for (MCPhysReg R : {W65816::IMG8, W65816::IMG9, W65816::IMG10,
                      W65816::IMG11, W65816::IMG12, W65816::IMG13,
                      W65816::IMG14, W65816::IMG15})
    MI.addOperand(MachineOperand::CreateReg(R, /*isDef=*/true,
                                            /*isImp=*/true, /*isKill=*/false,
                                            /*isDead=*/true));
}

SDValue W65816TargetLowering::LowerOperation(SDValue Op,
                                             SelectionDAG &DAG) const {
  switch (Op.getOpcode()) {
  case ISD::GlobalAddress:  return LowerGlobalAddress(Op, DAG);
  case ISD::BlockAddress:   return LowerBlockAddress(Op, DAG);
  case ISD::ExternalSymbol: return LowerExternalSymbol(Op, DAG);
  case ISD::BR_CC:          return LowerBR_CC(Op, DAG);
  case ISD::BRIND:          return LowerBRIND(Op, DAG);
  case ISD::SETCC:          return LowerSETCC(Op, DAG);
  case ISD::SELECT_CC:      return LowerSELECT_CC(Op, DAG);
  case ISD::SELECT: {
    // Custom-lower SELECT for i32 result: split into per-half
    // selects.  Without this, the legalizer's default (rewriting
    // SELECT to SELECT_CC against zero) produces SELECT_CC i32 of
    // a different shape that re-enters Custom and creates a cycle.
    if (Op.getValueType() != MVT::i32)
      return SDValue();
    SDValue Cond = Op.getOperand(0);
    SDValue TVal = Op.getOperand(1);
    SDValue FVal = Op.getOperand(2);
    SDLoc DL(Op);
    SDValue TLo = extractWide32Lo(DAG, DL, TVal);
    SDValue THi = extractWide32Hi(DAG, DL, TVal);
    SDValue FLo = extractWide32Lo(DAG, DL, FVal);
    SDValue FHi = extractWide32Hi(DAG, DL, FVal);
    SDValue Lo = DAG.getNode(ISD::SELECT, DL, MVT::i16, Cond, TLo, FLo);
    SDValue Hi = DAG.getNode(ISD::SELECT, DL, MVT::i16, Cond, THi, FHi);
    return buildWide32(DAG, DL, Lo, Hi);
  }
  case ISD::SIGN_EXTEND:
    if (Op.getValueType() == MVT::i32) return LowerExtend(Op, DAG);
    return LowerSignExtend(Op, DAG);
  case ISD::VASTART:        return LowerVASTART(Op, DAG, *this);
  case ISD::VAARG:          return LowerVAARG(Op, DAG);
  case ISD::SHL:
  case ISD::SRL:
  case ISD::SRA:            return LowerShift(Op, DAG);
  case ISD::ZERO_EXTEND:
  case ISD::ANY_EXTEND:     return LowerExtend(Op, DAG);
  case ISD::SIGN_EXTEND_INREG: return LowerSignExtendInReg(Op, DAG);
  case ISD::TRUNCATE:       return LowerTruncate(Op, DAG);
  case ISD::ADD:
  case ISD::SUB:
  case ISD::AND:
  case ISD::OR:
  case ISD::XOR:            return LowerI32Bin(Op, DAG);
  case ISD::MUL:
    if (Op.getValueType() == MVT::i32)
      return LowerMUL_I32(Op, DAG);
    // i16: X * K as shifts and adds -- `a[x][y]` of a [..][50] array, or a
    // 22-byte record's offset, ~35 cycles against ~95 for the call.  The
    // combiner does the same for 2^N +- 2^M (decomposeMulByConstant).
    // Anything else falls through to the __mulhi3 call.
    {
      static const bool Reduce = !getenv("W65816_DISABLE_MUL_SHIFT_ADD");
      if (Reduce)
        for (unsigned I = 0; I < 2; ++I)
          if (auto *C = dyn_cast<ConstantSDNode>(Op.getOperand(I)))
            if (SDValue R = mulConstShiftAdd(DAG, SDLoc(Op), MVT::i16,
                                             Op.getOperand(1 - I),
                                             C->getZExtValue(), 3))
              return R;
    }
    return SDValue();
  case ISD::LOAD:           return LowerLoad(Op, DAG);
  case ISD::STORE:          return LowerStore(Op, DAG);
  case ISD::Constant:       return LowerI32Constant(Op, DAG);
  // SJLJ EH: setup_dispatch is a no-op on this target — the dispatcher
  // logic lives entirely in the SJLJ runtime (_Unwind_SjLj_Resume +
  // longjmp into the function context's jmp_buf).  The isel layer
  // doesn't need to emit any code; just thread the chain through.
  case ISD::EH_SJLJ_SETUP_DISPATCH:
    return Op.getOperand(0);
  case ISD::TRAP:
  case ISD::DEBUGTRAP: {
    // Wrap the incoming chain in a W65816ISD::TRAP node; the InstrInfo.td
    // pattern (W65816trap) selects BRK_pseudo, which the AsmPrinter
    // expands to sentinel-store + BRK + self-loop.  Threading the chain
    // through keeps memory-ordering side effects honest (the trap is
    // observed after any prior store).
    SDLoc DL(Op);
    SDValue Chain = Op.getOperand(0);
    return DAG.getNode(W65816ISD::TRAP, DL, MVT::Other, Chain);
  }
  case ISD::DYNAMIC_STACKALLOC: return LowerDynamicStackalloc(Op, DAG);
  case ISD::STACKSAVE: {
    SDLoc DL(Op);
    EVT VT = Op.getValueType();
    SDValue Chain = Op.getOperand(0);
    // Around a VLA's scope: S, so that leaving the scope (each iteration of
    // a loop, say) gives the array back.
    if (DAG.getMachineFunction().getFrameInfo().hasVarSizedObjects()) {
      SDValue SP = DAG.getNode(W65816ISD::GETSP, DL,
                               DAG.getVTList(MVT::i16, MVT::Other), Chain);
      SDValue V = SP;
      if (VT != MVT::i16)
        V = buildWide32(DAG, DL, SP, DAG.getConstant(0, DL, MVT::i16));
      return DAG.getMergeValues({V, SP.getValue(1)}, DL);
    }
    // Otherwise 0 — SJLJ stores this into the function context but our
    // setjmp/longjmp manage SP directly, so the value is dead.
    SDValue Result;
    if (VT == MVT::i16)
      Result = DAG.getConstant(0, DL, MVT::i16);
    else
      Result = buildWide32(DAG, DL,
                           DAG.getConstant(0, DL, MVT::i16),
                           DAG.getConstant(0, DL, MVT::i16));
    return DAG.getMergeValues({Result, Chain}, DL);
  }
  case ISD::STACKRESTORE: {
    // S moves only for a VLA; without one there is nothing to restore.
    if (!DAG.getMachineFunction().getFrameInfo().hasVarSizedObjects())
      return Op.getOperand(0);
    SDLoc DL(Op);
    SDValue V = Op.getOperand(1);
    if (V.getValueType() == MVT::i32)
      V = extractWide32Lo(DAG, DL, V);
    return DAG.getNode(W65816ISD::SETSP, DL, MVT::Other, Op.getOperand(0), V);
  }
  case ISD::FRAMEADDR: {
    // FRAMEADDR(N): SJLJ uses N=0 (current frame).  We don't reserve a
    // frame pointer and SP isn't trivially CopyFromReg-able (no
    // register class).  Return Constant 0 — SJLJ uses it as an opaque
    // per-frame identifier; the SJLJ runtime tracks frames by jmp_buf
    // chaining (FnCtx::prev) rather than by FRAMEADDR value, so a
    // constant works for single-throw / non-nested-catch programs.
    // True multi-frame SJLJ would need a TSC-based unique value.
    SDLoc DL(Op);
    EVT VT = Op.getValueType();
    if (VT == MVT::i16)
      return DAG.getConstant(0, DL, MVT::i16);
    SDValue Lo = DAG.getConstant(0, DL, MVT::i16);
    SDValue Hi = DAG.getConstant(0, DL, MVT::i16);
    return buildWide32(DAG, DL, Lo, Hi);
  }
  default:
#ifndef NDEBUG
    Op.dump();
#endif
    llvm_unreachable("W65816: unexpected operation in LowerOperation");
  }
}

std::pair<unsigned, const TargetRegisterClass *>
W65816TargetLowering::getRegForInlineAsmConstraint(
    const TargetRegisterInfo *TRI, StringRef Constraint, MVT VT) const {
  // Strip leading '{' and trailing '}' for the long form.
  StringRef C = Constraint;
  if (C.size() >= 2 && C.front() == '{' && C.back() == '}')
    C = C.substr(1, C.size() - 2);

  // Any register: a direct-page one, or a pair of them for 32 bits.  Several
  // operands can have one each, and an instruction can name it: the operand
  // prints as its address, as in `lda %1` or `lda [%1]`.  (Not A: there is
  // only one, and no instruction takes it as an operand.)
  if (C == "r") {
    if (VT == MVT::i32 || VT == MVT::i64 || VT == MVT::f32 || VT == MVT::f64)
      return {0, &W65816::Wide32RegClass};
    return {0, &W65816::Img16RegClass};
  }

  if (VT == MVT::i8) {
    if (C == "a") return {W65816::A, &W65816::Acc8RegClass};
    if (C == "x") return {W65816::X, &W65816::Idx8RegClass};
    if (C == "y") return {W65816::Y, &W65816::Idx8RegClass};
  } else {  // i16 default; pointer types fold here too
    if (C == "a") return {W65816::A, &W65816::Acc16RegClass};
    if (C == "x") return {W65816::X, &W65816::Idx16RegClass};
    if (C == "y") return {W65816::Y, &W65816::Idx16RegClass};
  }
  return TargetLowering::getRegForInlineAsmConstraint(TRI, Constraint, VT);
}

SDValue W65816TargetLowering::LowerDynamicStackalloc(SDValue Op,
                                                     SelectionDAG &DAG) const {
  // (DYNAMIC_STACKALLOC chain, size, align) -> (ptr, chain).
  // Lowered as: stash entry SP -> DP $F4 (handled by emitPrologue when
  // MFI.hasVarSizedObjects), then `tsc; sec; sbc size; tcs; inc a`.
  // The epilogue restores SP from $F4.
  //
  // S no longer tells where the static frame is, so in such a function
  // eliminateFrameIndex reaches every local, argument and frame address
  // through the $F6 frame pointer.  STACKSAVE / STACKRESTORE around the
  // object's scope give the space back.
  SDLoc DL(Op);
  SDValue Chain = Op.getOperand(0);
  SDValue Size = Op.getOperand(1);
  EVT ResultVT = Op.getValueType();
  // Under ptr32, both the result pointer and the size are Wide32 i32
  // values.  Extract the i16 lo half of size (a VLA larger than 64KB
  // doesn't fit in our stack anyway), do the i16 ALLOCA, then build
  // the Wide32 result with bank=0 (stack is always bank 0).
  if (ResultVT == MVT::i32) {
    SDValue Size16 = (Size.getValueType() == MVT::i32)
                       ? extractWide32Lo(DAG, DL, Size)
                       : Size;
    SDValue ChainAndPtr = DAG.getNode(W65816ISD::ALLOCA, DL,
                                      DAG.getVTList(MVT::i16, MVT::Other),
                                      Chain, Size16);
    SDValue Ptr16 = ChainAndPtr.getValue(0);
    SDValue NewChain = ChainAndPtr.getValue(1);
    SDValue Bank = DAG.getConstant(0, DL, MVT::i16);
    SDValue Ptr32 = buildWide32(DAG, DL, Ptr16, Bank);
    return DAG.getMergeValues({Ptr32, NewChain}, DL);
  }
  SDValue ChainAndPtr = DAG.getNode(W65816ISD::ALLOCA, DL,
                                    DAG.getVTList(MVT::i16, MVT::Other),
                                    Chain, Size);
  SDValue Ptr = ChainAndPtr.getValue(0);
  SDValue NewChain = ChainAndPtr.getValue(1);
  return DAG.getMergeValues({Ptr, NewChain}, DL);
}

// sdiv x, +-2^k for i16, without __divhi3 (about 540 cycles): C's division
// rounds toward zero, so a negative x is biased by 2^k - 1 before the
// arithmetic shift,
//   q = (x + ((x >>s 15) >>u (16 - k))) >>s k,   negated for a negative divisor.
// Every shift here has a constant count, which LowerShift and the patterns
// keep inline (>>s 15 is four instructions).  `x / 2` is x plus its sign
// bit, shifted once.  Other types keep the node for the libcall, as before.
SDValue W65816TargetLowering::BuildSDIVPow2(SDNode *N, const APInt &Divisor,
                                            SelectionDAG &DAG,
                                            SmallVectorImpl<SDNode *> &Created)
    const {
  EVT VT = N->getValueType(0);
  if (VT != MVT::i16)
    return SDValue(N, 0);
  SDLoc DL(N);
  SDValue X = N->getOperand(0);
  bool Neg = Divisor.isNegative();
  unsigned K = Divisor.abs().countr_zero();
  SDValue Q = X;
  if (K > 0) {
    SDValue Bias;
    if (K == 1) {
      Bias = DAG.getNode(ISD::SRL, DL, VT, X, DAG.getConstant(15, DL, VT));
    } else {
      SDValue Sign = DAG.getNode(ISD::SRA, DL, VT, X, DAG.getConstant(15, DL, VT));
      Created.push_back(Sign.getNode());
      Bias = DAG.getNode(ISD::SRL, DL, VT, Sign, DAG.getConstant(16 - K, DL, VT));
    }
    Created.push_back(Bias.getNode());
    SDValue Sum = DAG.getNode(ISD::ADD, DL, VT, X, Bias);
    Created.push_back(Sum.getNode());
    Q = DAG.getNode(ISD::SRA, DL, VT, Sum, DAG.getConstant(K, DL, VT));
  }
  if (Neg) {
    if (K > 0)
      Created.push_back(Q.getNode());
    Q = DAG.getNode(ISD::SUB, DL, VT, DAG.getConstant(0, DL, VT), Q);
  }
  return Q;
}

// srem x, +-2^k for i16 (the sign of the divisor does not matter): the same
// bias, the low k bits, the bias taken off again,
//   r = ((x + bias) & (2^k - 1)) - bias.
SDValue W65816TargetLowering::BuildSREMPow2(SDNode *N, const APInt &Divisor,
                                            SelectionDAG &DAG,
                                            SmallVectorImpl<SDNode *> &Created)
    const {
  EVT VT = N->getValueType(0);
  if (VT != MVT::i16)
    return SDValue(N, 0);
  SDLoc DL(N);
  SDValue X = N->getOperand(0);
  unsigned K = Divisor.abs().countr_zero();
  if (K == 0)
    return DAG.getConstant(0, DL, VT);
  SDValue Bias;
  if (K == 1) {
    Bias = DAG.getNode(ISD::SRL, DL, VT, X, DAG.getConstant(15, DL, VT));
  } else {
    SDValue Sign = DAG.getNode(ISD::SRA, DL, VT, X, DAG.getConstant(15, DL, VT));
    Created.push_back(Sign.getNode());
    Bias = DAG.getNode(ISD::SRL, DL, VT, Sign, DAG.getConstant(16 - K, DL, VT));
  }
  Created.push_back(Bias.getNode());
  SDValue Sum = DAG.getNode(ISD::ADD, DL, VT, X, Bias);
  Created.push_back(Sum.getNode());
  SDValue Low = DAG.getNode(ISD::AND, DL, VT, Sum,
                            DAG.getConstant((1u << K) - 1, DL, VT));
  Created.push_back(Low.getNode());
  return DAG.getNode(ISD::SUB, DL, VT, Low, Bias);
}

SDValue W65816TargetLowering::LowerShift(SDValue Op, SelectionDAG &DAG) const {
  // i8 shifts: promote to i16, shift, truncate.  SRA promotes via SEXT
  // (preserves sign for arithmetic right shift); SHL/SRL via ZEXT
  // (logical / left shifts don't care about high bits).  This routes
  // i8 shifts through the same i16 fast paths and libcalls — no
  // parallel qi3 libcall set needed.  The DAG combiner would otherwise
  // narrow `(trunc (shl (zext X), K))` back to `(shl X, K)` of i8,
  // re-entering this hook in an infinite loop; the
  // `isTypeDesirableForOp(SHL/SRL/SRA, i8) -> false` override above
  // disables that combine.
  if (Op.getValueType() == MVT::i8) {
    SDLoc DL(Op);
    SDValue X = Op.getOperand(0);
    SDValue N = Op.getOperand(1);
    unsigned Ext = (Op.getOpcode() == ISD::SRA) ? ISD::SIGN_EXTEND
                                                : ISD::ZERO_EXTEND;
    SDValue X16 = DAG.getNode(Ext, DL, MVT::i16, X);
    SDValue N16 = N.getValueType() == MVT::i16
                      ? N
                      : DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i16, N);
    // Special case: i8 SRA by 7 of a sign-extended value is the
    // sign-fill operation — every result bit is the input's bit 7.
    // For sext(i8 x), bit 15 == bit 7, so `(sra (sext x), 7)` yields
    // the same result as `(sra (sext x), 15)`, which we have a tight
    // 4-insn pattern for via SRA15A.  Avoids the __ashrhi3 libcall
    // (~10 insns plus arg push/pop overhead) — abs8 dropped from 47
    // to 35 insns with this rewrite in place.
    if (Op.getOpcode() == ISD::SRA) {
      if (auto *C = dyn_cast<ConstantSDNode>(N)) {
        if (C->getZExtValue() == 7) {
          N16 = DAG.getConstant(15, DL, MVT::i16);
        }
      }
    }
    SDValue R16 = DAG.getNode(Op.getOpcode(), DL, MVT::i16, X16, N16);
    return DAG.getNode(ISD::TRUNCATE, DL, MVT::i8, R16);
  }
  // Constant i16 shifts are inline: tablegen has SHL/SRL patterns for
  // every count 1..15 (single-bit chains, XBA-and-mask for 8 and up) and
  // SRA patterns for 1, 2 and 15.  Returning Op leaves the node for those
  // patterns; returning SDValue() would fall into the generic Expand path,
  // which builds a BUILD_VECTOR magic-constant rewrite we cannot lower.
  SDValue Amount = Op.getOperand(1);
  if (Op.getValueType() == MVT::i16) {
    if (auto *C = dyn_cast<ConstantSDNode>(Amount)) {
      uint64_t N = C->getZExtValue();
      if (N >= 1 && N <= 15) {
        if (Op.getOpcode() != ISD::SRA || N <= 2 || N == 15)
          return Op;
        // Arithmetic shift by 3..14: shift logically, then sign-extend the
        // surviving 16-N bits, ((x >>u N) ^ M) - M with M the new sign
        // bit.  Eight cycles over the logical shift, where the one-bit
        // chain (`cmp #$8000 ; ror a`) costs five per bit and __ashrhi3
        // is a call plus a loop.
        SDLoc DL(Op);
        SDValue Srl = DAG.getNode(ISD::SRL, DL, MVT::i16, Op.getOperand(0),
                                  Amount);
        SDValue M = DAG.getConstant(0x8000u >> N, DL, MVT::i16);
        SDValue Flip = DAG.getNode(ISD::XOR, DL, MVT::i16, Srl, M);
        return DAG.getNode(ISD::SUB, DL, MVT::i16, Flip, M);
      }
    }
  }

  bool IsI32 = Op.getValueType() == MVT::i32;

  // Constant i32 shifts are inline for every count: each is a few i16
  // shifts of the halves, all of them inline (above).  The libcalls
  // (__ashlsi3 & co.) shift a bit at a time, ~26 cycles a bit plus the
  // call, so even the dearest inline form (a count of 7 or 15) wins by a
  // wide margin.  popcount, djb2-style hashes, CRCs and fixed-point
  // arithmetic all hit these.
  if (IsI32) {
    if (auto *C = dyn_cast<ConstantSDNode>(Amount)) {
      uint64_t N = C->getZExtValue();
      unsigned Op0 = Op.getOpcode();
      SDLoc DL(Op);
      SDValue X = Op.getOperand(0);
      if (N >= 1 && N <= 15) {
        SDValue Lo = extractWide32Lo(DAG, DL, X);
        SDValue Hi = extractWide32Hi(DAG, DL, X);
        SDValue ShN  = DAG.getConstant(N, DL, MVT::i16);
        SDValue ShCo = DAG.getConstant(16 - N, DL, MVT::i16);
        if (Op0 == ISD::SHL) {
          // (Hi:Lo) << N == ((Hi << N) | (Lo >> (16-N))) : (Lo << N)
          SDValue NewLo  = DAG.getNode(ISD::SHL, DL, MVT::i16, Lo, ShN);
          // Of a sign-extended i16 (an `int` index scaled to an offset)
          // the high half is the low one's sign and top bits together.
          // X may be lowered to its halves already, or not yet.
          if ((Hi.getOpcode() == ISD::SRA && Hi.getOperand(0) == Lo &&
               isa<ConstantSDNode>(Hi.getOperand(1)) &&
               Hi.getConstantOperandVal(1) == 15) ||
              DAG.ComputeNumSignBits(X) > 16)
            return buildWide32(DAG, DL, NewLo,
                               DAG.getNode(ISD::SRA, DL, MVT::i16, Lo, ShCo));
          SDValue HiTop  = DAG.getNode(ISD::SRL, DL, MVT::i16, Lo, ShCo);
          SDValue HiShl  = DAG.getNode(ISD::SHL, DL, MVT::i16, Hi, ShN);
          SDValue NewHi  = DAG.getNode(ISD::OR,  DL, MVT::i16, HiShl, HiTop);
          return buildWide32(DAG, DL, NewLo, NewHi);
        }
        // SRL/SRA by N: NewHi = Hi >> N (logical or arithmetic);
        // NewLo = (Lo >> N) | (Hi << (16-N)).
        SDValue NewHi  = DAG.getNode(Op0, DL, MVT::i16, Hi, ShN);
        SDValue LoTop  = DAG.getNode(ISD::SHL, DL, MVT::i16, Hi, ShCo);
        SDValue LoSrl  = DAG.getNode(ISD::SRL, DL, MVT::i16, Lo, ShN);
        SDValue NewLo  = DAG.getNode(ISD::OR,  DL, MVT::i16, LoSrl, LoTop);
        return buildWide32(DAG, DL, NewLo, NewHi);
      }
      // By 16 or more one half moves into the other and the rest is at
      // most an i16 shift of it.  `(u16)(x >> 16)`, the high word, is the
      // high half itself.
      if (N >= 16 && N <= 31) {
        SDValue Zero = DAG.getConstant(0, DL, MVT::i16);
        SDValue ShN = DAG.getConstant(N - 16, DL, MVT::i16);
        if (Op0 == ISD::SHL) {
          SDValue Lo = extractWide32Lo(DAG, DL, X);
          SDValue NewHi =
              N == 16 ? Lo : DAG.getNode(ISD::SHL, DL, MVT::i16, Lo, ShN);
          return buildWide32(DAG, DL, Zero, NewHi);
        }
        SDValue Hi = extractWide32Hi(DAG, DL, X);
        if (Op0 == ISD::SRL) {
          SDValue NewLo =
              N == 16 ? Hi : DAG.getNode(ISD::SRL, DL, MVT::i16, Hi, ShN);
          return buildWide32(DAG, DL, NewLo, Zero);
        }
        // SRA: the high half shifted arithmetically, and a high word of
        // copies of the sign.
        SDValue Fill = DAG.getNode(ISD::SRA, DL, MVT::i16, Hi,
                                   DAG.getConstant(15, DL, MVT::i16));
        SDValue NewLo =
            N == 16 ? Hi
                    : N == 31 ? Fill
                              : DAG.getNode(ISD::SRA, DL, MVT::i16, Hi, ShN);
        return buildWide32(DAG, DL, NewLo, Fill);
      }
    }
  }

  RTLIB::Libcall LC;
  switch (Op.getOpcode()) {
  case ISD::SHL: LC = IsI32 ? RTLIB::SHL_I32 : RTLIB::SHL_I16; break;
  case ISD::SRL: LC = IsI32 ? RTLIB::SRL_I32 : RTLIB::SRL_I16; break;
  case ISD::SRA: LC = IsI32 ? RTLIB::SRA_I32 : RTLIB::SRA_I16; break;
  default: llvm_unreachable("not a shift");
  }

  // Variable counts only: every constant count is inline above.
  SmallVector<SDValue, 2> Args = {Op.getOperand(0), Op.getOperand(1)};
  TargetLowering::MakeLibCallOptions Opts;
  Opts.setIsSigned(Op.getOpcode() == ISD::SRA);
  return makeLibCall(DAG, LC, Op.getValueType(), Args, Opts, SDLoc(Op)).first;
}

SDValue W65816TargetLowering::LowerGlobalAddress(SDValue Op,
                                                 SelectionDAG &DAG) const {
  auto *GA = cast<GlobalAddressSDNode>(Op);
  SDLoc DL(Op);
  EVT PtrVT = Op.getValueType();   // i16 in ptr16 mode, i32 in ptr32 mode
  if (PtrVT == MVT::i32) {
    // i32 GlobalAddress: build Wide32 from (i16 offset, i16 bank).
    //   Lo  = Wrapper(target)      → fixup_16        (offset bytes)
    //   Hi  = WrapperBank(target)  → fixup_bank16    (bank byte + 0 pad)
    // The linker / OMF Loader patch both halves so the runtime
    // pointer reflects the actual placed segment, not the link-time
    // text-base.  Resolves the long-standing "ldx #0 is hardcoded"
    // bug that broke toolbox-call pointer args.
    SDValue OffTgt = DAG.getTargetGlobalAddress(GA->getGlobal(), DL,
                                                MVT::i16, GA->getOffset());
    SDValue Lo = DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, OffTgt);
    SDValue Hi = DAG.getNode(W65816ISD::WrapperBank, DL, MVT::i16, OffTgt);
    return buildWide32(DAG, DL, Lo, Hi);
  }
  SDValue Tgt = DAG.getTargetGlobalAddress(GA->getGlobal(), DL, PtrVT,
                                           GA->getOffset());
  return DAG.getNode(W65816ISD::Wrapper, DL, PtrVT, Tgt);
}

// The operands of an inline asm are copied to their registers in the order
// they were written: `"a"(x), "y"(y)` gives `$a = COPY %x ; $y = COPY %y`.
// But a value reaches X, Y or the direct page through A, which by then is taken: the fast
// register allocator reloaded %y over it, greedy ran out of registers.
// Load A last.
//
// Two operands may also name the same register: `"a"(x), "a"(y)`.  Nothing
// before this looks at that, and the asm would see only one of the values.
void W65816TargetLowering::finalizeLowering(MachineFunction &MF) const {
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      if (!MI.isInlineAsm())
        continue;
      SmallDenseMap<Register, Register, 4> Loaded;
      MachineBasicBlock::iterator LoadA;
      bool FoundA = false;
      for (auto It = MI.getIterator(); It != MBB.begin();) {
        --It;
        if (It->isDebugInstr())
          continue;
        if (!It->isCopy() || !It->getOperand(1).getReg().isVirtual())
          break;
        Register Dst = It->getOperand(0).getReg();
        Register Src = It->getOperand(1).getReg();
        // The copy of an "r" operand to its class; it goes through A too.
        if (Dst.isVirtual())
          continue;
        auto [Prev, New] = Loaded.try_emplace(Dst, Src);
        if (!New && Prev->second != Src) {
          MI.emitInlineAsmError("two different operands in the same register");
          break;
        }
        if (Dst == W65816::A && !FoundA) {
          LoadA = It;
          FoundA = true;
        }
      }
      if (FoundA)
        MBB.splice(MI.getIterator(), &MBB, LoadA);
    }
  }
  TargetLowering::finalizeLowering(MF);
}

SDValue W65816TargetLowering::LowerBlockAddress(SDValue Op,
                                                SelectionDAG &DAG) const {
  auto *BA = cast<BlockAddressSDNode>(Op);
  SDLoc DL(Op);
  EVT PtrVT = Op.getValueType();
  SDValue Tgt = DAG.getTargetBlockAddress(BA->getBlockAddress(), MVT::i16,
                                          BA->getOffset());
  SDValue Lo = DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, Tgt);
  if (PtrVT != MVT::i32)
    return Lo;
  SDValue Hi = DAG.getNode(W65816ISD::WrapperBank, DL, MVT::i16, Tgt);
  return buildWide32(DAG, DL, Lo, Hi);
}

SDValue W65816TargetLowering::LowerExternalSymbol(SDValue Op,
                                                  SelectionDAG &DAG) const {
  auto *ES = cast<ExternalSymbolSDNode>(Op);
  SDLoc DL(Op);
  EVT PtrVT = Op.getValueType();
  if (PtrVT == MVT::i32) {
    SDValue OffTgt = DAG.getTargetExternalSymbol(ES->getSymbol(), MVT::i16);
    SDValue Lo = DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, OffTgt);
    SDValue Hi = DAG.getNode(W65816ISD::WrapperBank, DL, MVT::i16, OffTgt);
    return buildWide32(DAG, DL, Lo, Hi);
  }
  SDValue Tgt = DAG.getTargetExternalSymbol(ES->getSymbol(), PtrVT);
  return DAG.getNode(W65816ISD::Wrapper, DL, PtrVT, Tgt);
}

SDValue W65816TargetLowering::LowerFormalArguments(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::InputArg> &Ins, const SDLoc &DL,
    SelectionDAG &DAG, SmallVectorImpl<SDValue> &InVals) const {
  // ABI: first i16/i8 argument is passed in A; remaining arguments are
  // pushed by the caller right-to-left and read via stack-relative
  // addressing.  After JSL pushes 3 bytes of return address, the layout
  // viewed from the callee is:
  //   (high addr)  arg N-1
  //                ...
  //                arg 1
  //                ret-addr-bank   <- (4,S) when M=0
  //                ret-addr-hi     <- (3,S)
  //                ret-addr-lo     <- (2,S)
  //   (low addr)   <next push>     <- (1,S)
  //
  // Each i16 stack arg occupies 2 bytes.  arg 1 lives at (4,S).

  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  MachineRegisterInfo &MRI = MF.getRegInfo();

  // i32 first-arg ABI.  Two flavors as in LowerCall:
  //   - Legal-i32 (Wide32 reg class registered): single i32 InputArg.
  //   - Split-i32 (legacy): two i16 InputArgs both with OrigArgIndex==0.
  bool I32SplitFirstArg =
      Ins.size() >= 2 && Ins[0].VT == MVT::i16 && Ins[1].VT == MVT::i16 &&
      Ins[0].OrigArgIndex == 0 && Ins[1].OrigArgIndex == 0;
  // True iff the FIRST original arg spans 4 i16s (i.e., is i64).  Used
  // below to choose the Img16-via-STX_DP X-arg path for i64 callees,
  // which dodges greedy's TXA-bridge-clobbers-A spill bug.  i32-first
  // doesn't get the same treatment because the change pessimizes
  // simple functions like `int add32(int a, int b) { return a+b; }`
  // where greedy's regular A:X handling is fine.
  // Two shapes for i64-first-arg under different ptr modes:
  //   ptr16 (i32 illegal): Ins[0..3] = 4 i16 halves of arg0
  //   ptr32 (i32 legal):   Ins[0..1] = 2 i32 halves of arg0 — but the
  //                         IR-level "single i64 first arg" still splits
  //                         to 4 i16 in Outs/Ins because i64 isn't legal.
  //                         So the i16-form detection still applies here.
  bool I64FirstArg =
      Ins.size() >= 4 && Ins[0].VT == MVT::i16 && Ins[1].VT == MVT::i16 &&
      Ins[2].VT == MVT::i16 && Ins[3].VT == MVT::i16 &&
      Ins[0].OrigArgIndex == 0 && Ins[1].OrigArgIndex == 0 &&
      Ins[2].OrigArgIndex == 0 && Ins[3].OrigArgIndex == 0;
  // Also detect the i32-split shape: Ins[0..1] = 2 i32 halves of arg0
  // (with OrigArgIndex==0 on both).  This happens with ptr32 active and
  // i64 legalized via i32-split rather than i16-quad-split.
  if (!I64FirstArg && Ins.size() >= 2 && Ins[0].VT == MVT::i32 &&
      Ins[1].VT == MVT::i32 && Ins[0].OrigArgIndex == 0 &&
      Ins[1].OrigArgIndex == 0)
    I64FirstArg = true;

  unsigned ArgIdx = 0;
  // Stack offset is measured from S+1 (the WDC convention) and grows
  // upward as we walk through the stack-passed args.
  unsigned StackOffset = 4; // Skip 3 ret-addr bytes; first slot at S+4.
  for (const ISD::InputArg &Arg : Ins) {
    MVT VT = Arg.VT;
    if (VT != MVT::i16 && VT != MVT::i8 && VT != MVT::i32) {
      reportUnsupported(DAG, DL,
                        "unsupported argument type (only i8/i16/i32 halves "
                        "are representable in the W65816 ABI)");
      InVals.push_back(DAG.getUNDEF(VT)); // keep InVals aligned with Ins
      ++ArgIdx;
      continue;
    }

    if (ArgIdx == 0 && VT == MVT::i32) {
      // Whole-i32 first arg: lo half live-in via $a, hi via $x.
      // The W65816LowerWide32 pre-RA pass walks the resulting
      // REG_SEQUENCE and rewrites Wide32 uses into pairs of i16
      // operations — keeping AX32 out of the regalloc's pair-
      // allocation path entirely.
      // For i64-first-arg signatures (the IR has a single i64 arg
      // that splits to 2 i32 in Ins[0..1] under ptr32), route BOTH
      // halves through Img16.  Without this the regalloc emits
      // `TXA; STA spill_X; STA spill_A` at function entry — the TXA
      // clobbers $a (arg0_0) before the A-spill saves it, so both
      // spill slots end up holding arg0_1.  Caused __adddf3(1.5,2.5)
      // → 1.5 because the cb-test path read TXA-corrupted A.
      // Route the hi half through Img16 (DP-backed) for whole-i32 first
      // args.  The Idx16 (X-only) class collapses through the W65816LowerWide32
      // pre-RA pass to plain Acc16, after which regalloc treats both halves
      // as competing for $a — a TXA at the top of any non-trivial function
      // body destroys arg0_lo before it's spilled (silent miscompile of
      // every i32-arg function with > a few uses).  Img16 forces an
      // STX_DP at function entry, immune to A-reuse.  i64-first already
      // did this; under ptr32 the same hazard hits any i32 arg.
      const TargetRegisterClass *VRegLoRC =
          I64FirstArg ? &W65816::Img16RegClass : &W65816::Acc16RegClass;
      const TargetRegisterClass *VRegHiRC = &W65816::Img16RegClass;
      Register VRegLo = MRI.createVirtualRegister(VRegLoRC);
      Register VRegHi = MRI.createVirtualRegister(VRegHiRC);
      MRI.addLiveIn(W65816::A, VRegLo);
      MRI.addLiveIn(W65816::X, VRegHi);
      SDValue Lo = DAG.getCopyFromReg(Chain, DL, VRegLo, MVT::i16);
      SDValue Hi = DAG.getCopyFromReg(Chain, DL, VRegHi, MVT::i16);
      InVals.push_back(buildWide32(DAG, DL, Lo, Hi));
    } else if (ArgIdx == 0) {
      // First arg in A.  For i64-first-arg signatures (4 i16 halves of
      // arg0 with OrigArgIndex==0), route arg0_0 through Img16 the same
      // way ArgIdx==1 does — via an entry STA-to-DP-slot at function
      // entry.  Without this, the regalloc emits a TXA bridge for
      // arg0_1's spill that clobbers $a (= arg0_0) BEFORE arg0_0 has
      // been saved, and BOTH arg0_0 and arg0_1's spill slots end up
      // holding arg0_1.  Observed as `__adddf3(1.5, 2.5) → 1.5` because
      // the cb-test BEQ sees flags from a TXA-clobbered LDA cb path.
      const TargetRegisterClass *RC =
          (VT == MVT::i16)
              ? (I64FirstArg ? &W65816::Img16RegClass : &W65816::Acc16RegClass)
              : &W65816::Acc8RegClass;
      Register VReg = MRI.createVirtualRegister(RC);
      MRI.addLiveIn(W65816::A, VReg);
      InVals.push_back(DAG.getCopyFromReg(Chain, DL, VReg, VT));
    } else if (ArgIdx == 1 && I32SplitFirstArg) {
      // First-arg hi half (or arg0_ml for i64-first-arg): in X.
      // For i64-first-arg signatures (4 i16s with OrigArgIndex 0), use
      // Img16 so greedy parks the value in an IMG slot via STX_DP,
      // dodging the TXA-bridge-clobbers-A spill bug.  i32-first stays
      // on the original Idx16 path because the change pessimizes
      // simple cases (verified: vprintf's writeULong/__udivsi3 chain
      // crashes if i32-first is also rerouted).  Caught by udivmod.
      const TargetRegisterClass *RC = I64FirstArg ? &W65816::Img16RegClass
                                                  : &W65816::Idx16RegClass;
      Register VReg = MRI.createVirtualRegister(RC);
      MRI.addLiveIn(W65816::X, VReg);
      InVals.push_back(DAG.getCopyFromReg(Chain, DL, VReg, MVT::i16));
    } else if (VT == MVT::i32) {
      // i32 stack arg: 4 bytes, loaded as 2 i16 halves and assembled
      // via REG_SEQUENCE into a Wide32 SDValue.
      int FILo = MFI.CreateFixedObject(2, StackOffset, /*Immutable*/true);
      int FIHi = MFI.CreateFixedObject(2, StackOffset + 2, /*Immutable*/true);
      StackOffset += 4;
      SDValue FINLo = DAG.getFrameIndex(FILo, MVT::i16);
      SDValue FINHi = DAG.getFrameIndex(FIHi, MVT::i16);
      SDValue Lo = DAG.getLoad(MVT::i16, DL, Chain, FINLo,
                               MachinePointerInfo::getFixedStack(MF, FILo));
      SDValue Hi = DAG.getLoad(MVT::i16, DL, Chain, FINHi,
                               MachinePointerInfo::getFixedStack(MF, FIHi));
      InVals.push_back(buildWide32(DAG, DL, Lo, Hi));
    } else {
      // Subsequent args are loaded from the stack.  i8 args are
      // promoted to i16 slots (matching CC_W65816's CCPromoteToType)
      // so the load can run in the function's default 16-bit M mode
      // without needing a per-byte SEP/REP wrap; we then truncate the
      // i16 back to i8 for the IR.  i16 args are loaded directly.
      unsigned ObjSize = 2;
      int FI = MFI.CreateFixedObject(ObjSize, StackOffset, /*Immutable*/true);
      StackOffset += ObjSize;
      SDValue FIN = DAG.getFrameIndex(FI, MVT::i16);
      SDValue Val = DAG.getLoad(
          MVT::i16, DL, Chain, FIN,
          MachinePointerInfo::getFixedStack(MF, FI));
      if (VT == MVT::i8)
        Val = DAG.getNode(ISD::TRUNCATE, DL, MVT::i8, Val);
      InVals.push_back(Val);
    }
    ++ArgIdx;
  }

  // Vararg support: stash the FrameIndex of the next stack-arg slot
  // (where the caller's first vararg lives) so VASTART can use it
  // as the va_list start.  StackOffset has been advanced past every
  // named stack arg; the first vararg sits at SP + StackOffset.
  if (IsVarArg) {
    int FI = MFI.CreateFixedObject(2, StackOffset, /*Immutable=*/true);
    auto *FuncInfo = MF.getInfo<W65816MachineFunctionInfo>();
    FuncInfo->setVarArgsFrameIndex(FI);
  }

  return Chain;
}

// A callee in libgcc.s known to touch only A, X, Y, the stack, the $E0..$EF
// scratch (and $F0 for the signed 32-bit divides), restoring DBR: its call
// is a JSLlight, which leaves IMG0..IMG7 out of the clobbers (see the
// JSLlight definition).  A compiler libcall reaches here as an external
// symbol; a call the program wrote (memcpy) as a declared function -- a
// definition in this module is not the runtime's helper.  Anything added
// here must be checked against the helper's code: one that starts using
// an IMG word (or calls compiled C) has to come off the list.
static bool isLightCallee(SDValue Callee) {
  static const bool Disabled = getenv("W65816_DISABLE_LIGHT_CALLS");
  if (Disabled)
    return false;
  StringRef Name;
  if (auto *ES = dyn_cast<ExternalSymbolSDNode>(Callee)) {
    Name = ES->getSymbol();
  } else if (auto *GA = dyn_cast<GlobalAddressSDNode>(Callee)) {
    auto *F = dyn_cast<Function>(GA->getGlobal());
    if (!F || !F->isDeclaration())
      return false;
    Name = F->getName();
  } else {
    return false;
  }
  return StringSwitch<bool>(Name)
      .Cases({"__mulhi3", "__mulhisi3", "__umulhisi3", "__mulsi3"}, true)
      .Cases({"__udivhi3", "__umodhi3", "__divhi3", "__modhi3"}, true)
      .Cases({"__udivsi3", "__umodsi3", "__divsi3", "__modsi3"}, true)
      .Cases({"__ashlhi3", "__lshrhi3", "__ashrhi3"}, true)
      .Cases({"__ashlsi3", "__lshrsi3", "__ashrsi3"}, true)
      .Cases({"memcpy", "memmove", "memset"}, true)
      .Default(false);
}

// What a load or store can address without arithmetic of its own: a far
// pointer plus a constant in Y (`ldy #K ; lda [dp],y`), a global plus a
// constant, or a global plus an index in X (`lda G+K,x`).  Y and X are
// unsigned 16-bit, so a NEGATIVE offset is not a mode at all: the access
// pays an i32 add of the pointer and a staging of the result.  The default
// (any signed 16-bit offset) let loop strength reduction run a loop over
// an array of records on a pointer to a later field, every other field at
// a negative offset -- Space Taxi's sprite-cache scan did four such i32
// adds per entry.  A register base plus an index and a constant is left
// out too: the index would need its own add.
bool W65816TargetLowering::isLegalAddressingMode(const DataLayout &DL,
                                                 const AddrMode &AM, Type *Ty,
                                                 unsigned AS,
                                                 Instruction *I) const {
  static const bool Disabled = getenv("W65816_DISABLE_ADDR_MODES");
  if (Disabled)
    return TargetLowering::isLegalAddressingMode(DL, AM, Ty, AS, I);
  if (AM.BaseOffs < 0 || AM.BaseOffs > 0xFFFF)
    return false;
  if (AM.Scale != 0 && AM.Scale != 1)
    return false;
  if (AM.Scale && AM.HasBaseReg && (AM.BaseGV || AM.BaseOffs))
    return false;
  return true;
}

SDValue
W65816TargetLowering::LowerCall(TargetLowering::CallLoweringInfo &CLI,
                                SmallVectorImpl<SDValue> &InVals) const {
  // Multi-arg ABI: arg 0 in A, args 1..N-1 pushed in REVERSE order via
  // PUSH16 (PHA) so the callee's `(4,S)` reads pick up arg 1, `(6,S)`
  // gets arg 2, etc.  CALLSEQ_START records the byte count;
  // ADJCALLSTACKUP after the call emits `tsc;clc;adc #N;tcs` to
  // release the pushed bytes (eliminateCallFramePseudoInstr).
  SelectionDAG &DAG = CLI.DAG;
  SDLoc &DL = CLI.DL;
  SDValue Chain = CLI.Chain;
  SDValue Callee = CLI.Callee;
  auto &Outs = CLI.Outs;
  auto &OutVals = CLI.OutVals;
  auto &Ins = CLI.Ins;

  if (CLI.IsTailCall)
    CLI.IsTailCall = false;
  // Up to 4 return halves (i64 split): i8/i16 in A; i32 in A:X;
  // i64 in A:X:Y plus DP $F0..$F1 for the highest half.  See
  // LowerReturn comment for the ABI.
  if (Ins.size() > 4) {
    reportUnsupported(DAG, DL,
                      "return type wider than 64 bits is not supported");
    for (const ISD::InputArg &I : Ins)
      InVals.push_back(DAG.getUNDEF(I.VT)); // keep InVals aligned with Ins
    return Chain;
  }

  // Indirect calls (function pointers): redirect through the runtime
  // trampoline `__jsl_indir`.  The 65816 has no JSL-indirect; instead,
  // we store the dynamic target to a fixed bank-0 slot ($00:00B8 — see
  // libgcc.s for why) and JSL the trampoline, which does
  // `JMP ($00B8)`.  JMP (abs) reads its vector from bank 0 unconditionally,
  // so anchoring the slot in bank 0 makes the dispatch work under GS/OS
  // Loader / GNO non-bank-0 placement (where the program's BSS would
  // otherwise live in PBR — the JMP couldn't reach it).  Single-bank
  // assumption remains on the *target's* code (JMP indirect keeps PBR).
  bool IsIndirect = !isa<GlobalAddressSDNode>(Callee) &&
                    !isa<ExternalSymbolSDNode>(Callee);
  if (IsIndirect) {
    // Emit a constant-address store: tblgen pattern (store Acc16,
    // (iPTR imm:$addr)) -> STA_Long $0000B8 (4-byte abs-long, bank
    // explicit, ignores DBR).
    SDValue ConstAddr =
        DAG.getConstant(0xB8, DL,
                        getPointerTy(DAG.getDataLayout()));
    Chain = DAG.getStore(Chain, DL, Callee, ConstAddr,
                         MachinePointerInfo());
    // Replace the callee with __jsl_indir for the actual JSL.
    Callee = DAG.getExternalSymbol("__jsl_indir", MVT::i16);
  }

  for (const ISD::OutputArg &O : Outs) {
    if (O.VT != MVT::i16 && O.VT != MVT::i8 && O.VT != MVT::i32) {
      reportUnsupported(DAG, DL,
                        "unsupported argument type (only i8/i16/i32 halves "
                        "are representable in the W65816 ABI)");
      for (const ISD::InputArg &I : Ins)
        InVals.push_back(DAG.getUNDEF(I.VT)); // keep InVals aligned with Ins
      return Chain;
    }
  }

  // i32 first-arg ABI.  Two flavors:
  //   - Legal-i32: Outs[0].VT == i32 (whole pair).  Pass in AX32.
  //   - Split-i32 (legacy): Outs[0]/Outs[1] both i16 with OrigArgIndex==0.
  //     Pass low in A, high in X.
  bool I32WholeFirstArg =
      !Outs.empty() && Outs[0].VT == MVT::i32;
  bool I32SplitFirstArg =
      Outs.size() >= 2 && Outs[0].VT == MVT::i16 && Outs[1].VT == MVT::i16 &&
      Outs[0].OrigArgIndex == 0 && Outs[1].OrigArgIndex == 0;
  unsigned FirstStackArg = I32WholeFirstArg ? 1
                          : I32SplitFirstArg ? 2 : 1;

  // A struct passed by value travels as the address of a copy (`byval`),
  // and the copy is ours to make: clang hands over the original.  Before
  // CALLSEQ_START, since the copy may itself be a call to memcpy.
  for (unsigned i = 0, e = Outs.size(); i != e; ++i) {
    const ISD::ArgFlagsTy &Flags = Outs[i].Flags;
    if (!Flags.isByVal())
      continue;
    MachineFrameInfo &MFI = DAG.getMachineFunction().getFrameInfo();
    EVT PtrVT = OutVals[i].getValueType();
    uint64_t Size = Flags.getByValSize();
    // S has no alignment to rely on: round up inside a larger slot for a
    // struct that asks for more than its types do.
    uint64_t Al = Flags.getNonZeroByValAlign().value();
    uint64_t Extra = Al > 2 ? Al - 1 : 0;
    int FI = MFI.CreateStackObject(std::max<uint64_t>(Size + Extra, 1),
                                   Align(1), /*isSpillSlot=*/false);
    SDValue Copy = DAG.getFrameIndex(FI, PtrVT);
    if (Extra) {
      Copy = DAG.getNode(ISD::ADD, DL, PtrVT, Copy,
                         DAG.getConstant(Extra, DL, PtrVT));
      Copy = DAG.getNode(ISD::AND, DL, PtrVT, Copy,
                         DAG.getSignedConstant(-(int64_t)Al, DL, PtrVT));
    }
    if (Size)
      Chain = DAG.getMemcpy(Chain, DL, Copy, OutVals[i],
                            DAG.getConstant(Size, DL, PtrVT), Align(1),
                            /*isVolatile=*/false, /*AlwaysInline=*/false,
                            /*CI=*/nullptr, /*OverrideTailCall=*/false,
                            MachinePointerInfo(), MachinePointerInfo());
    OutVals[i] = Copy;
  }

  // i8 stack args are promoted to i16 (2-byte slots) so the callee can
  // read them with a 16-bit M load — matches LowerFormalArguments and
  // CC_W65816's CCPromoteToType<i16>.  i32 stack args occupy 4 bytes
  // (2 PUSH16s).
  unsigned StackBytes = 0;
  for (unsigned i = FirstStackArg; i < Outs.size(); ++i)
    StackBytes += (Outs[i].VT == MVT::i32) ? 4 : 2;

  Chain = DAG.getCALLSEQ_START(Chain, StackBytes, 0, DL);

  // Push stack-passed args in reverse so arg FirstStackArg ends up at
  // the lowest post-JSL stack-relative offset (4,S).  Each push uses A
  // by default; if the value being pushed is already a `CopyFromReg X`
  // (e.g. forwarding the i32-first-arg-in-A:X hi half), push directly
  // from X via PHX — saves the TXA + A-spill round-trip that would
  // otherwise be required.
  SDValue Glue;
  // Helper: push a single i16-sized value via PHA.
  auto pushI16 = [&](SDValue V) {
    bool ViaX = false;
    if (V.getOpcode() == ISD::CopyFromReg) {
      auto *RegN = dyn_cast<RegisterSDNode>(V.getOperand(1).getNode());
      if (RegN) {
        Register R = RegN->getReg();
        if (R.isPhysical() && R == W65816::X) {
          ViaX = true;
        } else if (R.isVirtual()) {
          MachineRegisterInfo &MRI = DAG.getMachineFunction().getRegInfo();
          if (MRI.getRegClass(R) == &W65816::Idx16RegClass) {
            for (auto &LI : MRI.liveins())
              if (LI.second == R && LI.first == W65816::X) {
                ViaX = true;
                break;
              }
          }
        }
      }
    }
    if (ViaX) {
      Chain = DAG.getCopyToReg(Chain, DL, W65816::X, V, Glue);
      Glue = Chain.getValue(1);
      Chain = DAG.getNode(W65816ISD::PUSH_X, DL,
                          DAG.getVTList(MVT::Other, MVT::Glue), Chain, Glue);
    } else {
      Chain = DAG.getCopyToReg(Chain, DL, W65816::A, V, Glue);
      Glue = Chain.getValue(1);
      Chain = DAG.getNode(W65816ISD::PUSH, DL,
                          DAG.getVTList(MVT::Other, MVT::Glue), Chain, Glue);
    }
    Glue = Chain.getValue(1);
  };

  for (int i = (int)Outs.size() - 1; i >= (int)FirstStackArg; --i) {
    SDValue V = OutVals[i];
    if (Outs[i].VT == MVT::i32) {
      // Push i32 stack arg: hi half first (lands at higher address),
      // lo half second (lands at lower address = the slot the callee
      // reads as the start of the i32).
      SDValue Lo = extractWide32Lo(DAG, DL, V);
      SDValue Hi = extractWide32Hi(DAG, DL, V);
      pushI16(Hi);
      pushI16(Lo);
      continue;
    }
    if (Outs[i].VT == MVT::i8)
      V = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i16, V);
    pushI16(V);
  }

  // i32 first-arg.  Whole (legal-i32): split into lo/hi and copy
  // to $a/$x separately — avoids AX32 in the MIR (see
  // W65816LowerWide32).  Split-i32 (legacy 2-i16): hi in X first,
  // then lo in A below.
  if (I32WholeFirstArg) {
    SDValue Lo = extractWide32Lo(DAG, DL, OutVals[0]);
    SDValue Hi = extractWide32Hi(DAG, DL, OutVals[0]);
    Chain = DAG.getCopyToReg(Chain, DL, W65816::X, Hi, Glue);
    Glue = Chain.getValue(1);
    Chain = DAG.getCopyToReg(Chain, DL, W65816::A, Lo, Glue);
    Glue = Chain.getValue(1);
  } else if (I32SplitFirstArg) {
    Chain = DAG.getCopyToReg(Chain, DL, W65816::X, OutVals[1], Glue);
    Glue = Chain.getValue(1);
  }

  // Arg 0 in A — only for non-whole-i32 first-arg.  Whole-i32
  // already copied to A/X above.
  if (!I32WholeFirstArg && !OutVals.empty()) {
    Chain = DAG.getCopyToReg(Chain, DL, W65816::A, OutVals[0], Glue);
    Glue = Chain.getValue(1);
  }

  // Callee target type must match iPTR (i16 in ptr16, i32 in ptr32).
  // The CALL SDNode's operand-type profile (SDT_W65816Call) is iPTR;
  // hardcoding MVT::i16 here mismatches under p:32:16.
  EVT CalleeVT = getPointerTy(DAG.getDataLayout());
  if (auto *GA = dyn_cast<GlobalAddressSDNode>(Callee))
    Callee = DAG.getTargetGlobalAddress(GA->getGlobal(), DL, CalleeVT);
  else if (auto *ES = dyn_cast<ExternalSymbolSDNode>(Callee))
    Callee = DAG.getTargetExternalSymbol(ES->getSymbol(), CalleeVT);

  SmallVector<SDValue, 4> CallOps = {Chain, Callee};
  if (I32WholeFirstArg) {
    CallOps.push_back(DAG.getRegister(W65816::A, MVT::i16));
    CallOps.push_back(DAG.getRegister(W65816::X, MVT::i16));
  } else if (!OutVals.empty()) {
    CallOps.push_back(DAG.getRegister(W65816::A, Outs[0].VT));
    if (I32SplitFirstArg)
      CallOps.push_back(DAG.getRegister(W65816::X, Outs[1].VT));
  }
  if (Glue.getNode())
    CallOps.push_back(Glue);

  Chain = DAG.getNode(isLightCallee(Callee) ? W65816ISD::CALL_LIGHT
                                             : W65816ISD::CALL,
                      DL, DAG.getVTList(MVT::Other, MVT::Glue), CallOps);
  Glue = Chain.getValue(1);

  Chain = DAG.getCALLSEQ_END(Chain, StackBytes, 0, Glue, DL);
  Glue = Chain.getValue(1);

  // Read return value(s).  Mirrors LowerReturn: i8/i16 in A, i32 in
  // AX32 (whole) or split A/X (legacy), and 4-half (i64 / 2x i32) in
  // A, X, Y, DPF0.  i32 Ins are read as a single i32 from the half
  // pair (A:X for the first, Y:DPF0 for a second-pair-of-halves).
  // Whole-i32 single return: read lo from $a, hi from $x.  Avoids
  // using AX32 in the SDAG / MIR — see W65816LowerWide32 pass.
  if (Ins.size() == 1 && Ins[0].VT == MVT::i32) {
    SDValue Lo = DAG.getCopyFromReg(Chain, DL, W65816::A, MVT::i16, Glue);
    Chain = Lo.getValue(1);
    Glue  = Lo.getValue(2);
    SDValue Hi = DAG.getCopyFromReg(Chain, DL, W65816::X, MVT::i16, Glue);
    Chain = Hi.getValue(1);
    Glue  = Hi.getValue(2);
    InVals.push_back(buildWide32(DAG, DL, Lo, Hi));
    return Chain;
  }
  // Build a flat list of i16 halves expected from the call.  Then
  // walk it, copying from A, X, Y, DPF0 in order.  Re-assemble i32
  // halves into a Wide32 SDValue at the end.
  SmallVector<MVT, 4> ExpVT;
  bool BadRet = false;
  for (unsigned i = 0, e = Ins.size(); i != e; ++i) {
    MVT VT = Ins[i].VT;
    if (VT == MVT::i32) {
      ExpVT.push_back(MVT::i16);
      ExpVT.push_back(MVT::i16);
    } else if (VT == MVT::i16 || VT == MVT::i8) {
      ExpVT.push_back(VT);
    } else {
      reportUnsupported(DAG, DL,
                        "unsupported return value type (only i8/i16/i32 "
                        "halves are representable in the W65816 ABI)");
      BadRet = true;
    }
  }
  if (!BadRet && ExpVT.size() > 4) {
    reportUnsupported(DAG, DL,
                      "return type wider than 64 bits is not supported");
    BadRet = true;
  }
  if (BadRet) {
    for (const ISD::InputArg &I : Ins)
      InVals.push_back(DAG.getUNDEF(I.VT)); // keep InVals aligned with Ins
    return Chain;
  }
  static constexpr Register RetRegs[4] = {W65816::A, W65816::X, W65816::Y,
                                          W65816::DPF0};
  SmallVector<SDValue, 4> Halves;
  for (unsigned i = 0; i != ExpVT.size(); ++i) {
    SDValue V = DAG.getCopyFromReg(Chain, DL, RetRegs[i], ExpVT[i], Glue);
    Chain = V.getValue(1);
    Glue  = V.getValue(2);
    Halves.push_back(V);
  }
  // Re-pack halves into the original Ins shape (i32s rebuild via
  // REG_SEQUENCE; i8/i16 pass through).
  unsigned hi = 0;
  for (unsigned i = 0, e = Ins.size(); i != e; ++i) {
    if (Ins[i].VT == MVT::i32) {
      InVals.push_back(buildWide32(DAG, DL, Halves[hi], Halves[hi + 1]));
      hi += 2;
    } else {
      InVals.push_back(Halves[hi]);
      hi += 1;
    }
  }
  return Chain;
}

SDValue W65816TargetLowering::LowerReturn(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs,
    const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
    SelectionDAG &DAG) const {
  // Return ABI:
  //   i8/i16:  value in A.
  //   i32:     low half (Outs[0]) in A, high half (Outs[1]) in X.
  //   i64:     halves in A, X, Y, and a fixed direct-page slot at $F0..$F1
  //            (Outs[0..2] -> A,X,Y; Outs[3] stored to the DP slot).
  //   wider:   not yet supported.
  // Type legalization splits an i32 into 2 consecutive i16 Outs and an
  // i64 into 4.  Emission order matters: we copy the *highest* halves
  // first so that the regalloc can place each through A (the only
  // ALU reg) without conflict.  The TAX/TAY in copyPhysReg preserves
  // A, so subsequent low-half copies to A don't clobber.
  // With i32 legal, an Outs entry may be MVT::i32; we expand each i32
  // into its two i16 halves (sub_lo/sub_hi via EXTRACT_SUBREG) so the
  // legacy A/X/Y/DPF0 4-half return ABI continues to work for the
  // multi-half return cases (i64 returned as 2 i32, struct of 2 long
  // returned as 2 i32, etc.).
  SmallVector<MVT, 4> ExpVT;
  SmallVector<SDValue, 4> ExpVals;
  for (unsigned i = 0; i != Outs.size(); ++i) {
    MVT VT = Outs[i].VT;
    if (VT == MVT::i32) {
      ExpVT.push_back(MVT::i16);
      ExpVT.push_back(MVT::i16);
      ExpVals.push_back(extractWide32Lo(DAG, DL, OutVals[i]));
      ExpVals.push_back(extractWide32Hi(DAG, DL, OutVals[i]));
    } else if (VT == MVT::i16 || VT == MVT::i8) {
      ExpVT.push_back(VT);
      ExpVals.push_back(OutVals[i]);
    } else {
      reportUnsupported(DAG, DL,
                        "unsupported return value type (only i8/i16/i32 "
                        "halves are representable in the W65816 ABI)");
      return DAG.getNode(W65816ISD::RET_GLUE, DL, MVT::Other, Chain);
    }
  }
  if (ExpVT.size() > 4) {
    reportUnsupported(DAG, DL,
                      "return type wider than 64 bits is not supported");
    return DAG.getNode(W65816ISD::RET_GLUE, DL, MVT::Other, Chain);
  }

  // Single whole-i32 return: copy directly to AX32 instead of two
  // halves to A and X.  Saves the regalloc/coalescer some work.
  bool I32WholeReturn = (Outs.size() == 1 && Outs[0].VT == MVT::i32);
  SDValue Glue;
  SmallVector<SDValue, 8> RetOps(1, Chain);

  if (I32WholeReturn) {
    // Split the i32 OutVal into lo/hi and copy each separately to
    // $a / $x (no AX32 in the SDAG — see W65816LowerWide32).
    SDValue Lo = extractWide32Lo(DAG, DL, OutVals[0]);
    SDValue Hi = extractWide32Hi(DAG, DL, OutVals[0]);
    Chain = DAG.getCopyToReg(Chain, DL, W65816::X, Hi, Glue);
    Glue = Chain.getValue(1);
    Chain = DAG.getCopyToReg(Chain, DL, W65816::A, Lo, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(W65816::A, MVT::i16));
    RetOps.push_back(DAG.getRegister(W65816::X, MVT::i16));
    RetOps[0] = Chain;
    if (Glue.getNode())
      RetOps.push_back(Glue);
    return DAG.getNode(W65816ISD::RET_GLUE, DL, MVT::Other, RetOps);
  }

  // Outs[3] -> DP $F0 via CopyToReg(DPF0).  Using the DPF0 fake physreg
  // (lowered to `STA $F0` by copyPhysReg) is critical: a generic
  // ISD::STORE with addr=0xF0 lowered to `sta (d,s),y`, an indirect
  // through the DBR, which silently misbehaved when DBR != 0.  STA dp
  // uses D + dp directly and is unaffected by DBR.  Done first so its
  // computation can use A freely before A holds the low result.  Glued
  // to RET_GLUE via the RetOps Register entry below so DCE doesn't
  // strip the COPY.
  // Use the expanded i16-half list (i32 outs split into 2 i16 halves).
  if (ExpVals.size() >= 4) {
    Chain = DAG.getCopyToReg(Chain, DL, W65816::DPF0, ExpVals[3], Glue);
    Glue = Chain.getValue(1);
  }
  if (ExpVals.size() >= 3) {
    Chain = DAG.getCopyToReg(Chain, DL, W65816::Y, ExpVals[2], Glue);
    Glue = Chain.getValue(1);
  }
  if (ExpVals.size() >= 2) {
    Chain = DAG.getCopyToReg(Chain, DL, W65816::X, ExpVals[1], Glue);
    Glue = Chain.getValue(1);
  }
  if (!ExpVals.empty()) {
    Chain = DAG.getCopyToReg(Chain, DL, W65816::A, ExpVals[0], Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(W65816::A, ExpVT[0]));
  }
  if (ExpVals.size() >= 2)
    RetOps.push_back(DAG.getRegister(W65816::X, ExpVT[1]));
  if (ExpVals.size() >= 3)
    RetOps.push_back(DAG.getRegister(W65816::Y, ExpVT[2]));
  if (ExpVals.size() >= 4)
    RetOps.push_back(DAG.getRegister(W65816::DPF0, ExpVT[3]));

  RetOps[0] = Chain;
  if (Glue.getNode())
    RetOps.push_back(Glue);

  return DAG.getNode(W65816ISD::RET_GLUE, DL, MVT::Other, RetOps);
}

// A float / double compare that the operand's bit pattern alone decides,
// done as integer compares instead of a soft-float libcall (__eqsf2,
// __unorddf2, __gtdf2, ...).  InstCombine makes most of these out of
// integer code: `(bits & ~sign) == 0` becomes `x == 0.0`, a magnitude test
// against the exponent mask becomes `fabs(x) == inf` or `x ord 0.0`.
//
// With B the operand's bits, A = B with the sign cleared and Inf the bits
// of +infinity, every rule below is exact for every input -- NaNs, signed
// zeros and subnormals included -- under IEEE semantics, which the
// runtime's helpers follow (compiler-rt's contract):
//   * a NaN is exactly A > Inf, so `ord` is A <= Inf;
//   * x == C for a non-NaN C is B == bits(C), or A == 0 when C is a zero;
//   * the non-negative floats order as their bit patterns do and every NaN
//     lies above Inf, so fabs(x) against C >= 0 is an unsigned compare of
//     A, bounded by Inf where a NaN must answer false;
//   * against a zero: x > 0 is B in [1, Inf], x < 0 is B in
//     [Sign + 1, Sign | Inf], x != 0 ordered is A in [1, Inf], and >= / <=
//     add the other zero's pattern.
// The unordered predicates are the negations of the ordered ones.  Anything
// else (a NaN constant, relational compares against other constants, two
// variables) stays a libcall.
static SDValue combineFPSetCCConst(SDNode *N, SelectionDAG &DAG) {
  SDValue X = N->getOperand(0);
  SDValue Y = N->getOperand(1);
  EVT FVT = X.getValueType();
  if (FVT != MVT::f32 && FVT != MVT::f64)
    return SDValue();
  ISD::CondCode CC = cast<CondCodeSDNode>(N->getOperand(2))->get();
  if (isa<ConstantFPSDNode>(X) && !isa<ConstantFPSDNode>(Y)) {
    std::swap(X, Y);
    CC = ISD::getSetCCSwappedOperands(CC);
  }
  // The NaN-agnostic codes (fast-math) may give either answer for a NaN;
  // take the ordered one's.  Then reduce the unordered codes to their
  // ordered inverses.
  switch (CC) {
  case ISD::SETEQ: CC = ISD::SETOEQ; break;
  case ISD::SETNE: CC = ISD::SETUNE; break;
  case ISD::SETLT: CC = ISD::SETOLT; break;
  case ISD::SETLE: CC = ISD::SETOLE; break;
  case ISD::SETGT: CC = ISD::SETOGT; break;
  case ISD::SETGE: CC = ISD::SETOGE; break;
  default: break;
  }
  bool Negate = false;
  switch (CC) {
  case ISD::SETUEQ: case ISD::SETUNE: case ISD::SETUO:
  case ISD::SETULT: case ISD::SETULE: case ISD::SETUGT: case ISD::SETUGE:
    CC = ISD::getSetCCInverse(CC, FVT);
    Negate = true;
    break;
  default:
    break;
  }

  SDLoc DL(N);
  EVT VT = N->getValueType(0);
  unsigned W = FVT.getSizeInBits();
  EVT IVT = EVT::getIntegerVT(*DAG.getContext(), W);
  APInt Sign = APInt::getSignMask(W);
  APInt Inf = APFloat::getInf(FVT.getFltSemantics()).bitcastToAPInt();
  APInt Zero = APInt::getZero(W);
  auto bitsOf = [&](SDValue V) { return DAG.getBitcast(IVT, V); };
  auto magOf = [&](SDValue V) {
    return DAG.getNode(ISD::AND, DL, IVT, bitsOf(V),
                       DAG.getConstant(~Sign, DL, IVT));
  };
  auto cmp = [&](SDValue L, const APInt &R, ISD::CondCode IntCC) {
    return DAG.getSetCC(DL, VT, L, DAG.getConstant(R, DL, IVT), IntCC);
  };
  // Lo <= V <= Hi, unsigned: one subtract and one compare.
  auto inRange = [&](SDValue V, const APInt &Lo, const APInt &Hi) {
    SDValue Off = DAG.getNode(ISD::SUB, DL, IVT, V,
                              DAG.getConstant(Lo, DL, IVT));
    return cmp(Off, Hi - Lo, ISD::SETULE);
  };
  auto either = [&](SDValue L, SDValue R) {
    return DAG.getNode(ISD::OR, DL, VT, L, R);
  };
  auto done = [&](SDValue R) {
    return Negate ? DAG.getLogicalNOT(DL, R, VT) : R;
  };

  // x ord x, and x == x / >= / <= x, which are true unless x is a NaN.
  if (X == Y) {
    if (CC == ISD::SETO || CC == ISD::SETOEQ || CC == ISD::SETOGE ||
        CC == ISD::SETOLE)
      return done(cmp(magOf(X), Inf, ISD::SETULE));
    return SDValue();
  }
  auto *C = dyn_cast<ConstantFPSDNode>(Y);
  if (!C || C->isNaN())
    return SDValue();
  if (CC == ISD::SETO)
    return done(cmp(magOf(X), Inf, ISD::SETULE));
  APInt CB = C->getValueAPF().bitcastToAPInt();

  if (X.getOpcode() == ISD::FABS && (!C->isNegative() || C->isZero())) {
    SDValue A = magOf(X.getOperand(0));
    APInt CM = CB & ~Sign;
    switch (CC) {
    case ISD::SETOEQ: return done(cmp(A, CM, ISD::SETEQ));
    case ISD::SETOLT: return done(cmp(A, CM, ISD::SETULT));
    case ISD::SETOLE: return done(cmp(A, CM, ISD::SETULE));
    case ISD::SETOGE: return done(inRange(A, CM, Inf));
    case ISD::SETOGT:
      if (CM == Inf)
        return SDValue();
      return done(inRange(A, CM + 1, Inf));
    case ISD::SETONE:
      if (CM == Inf)
        return done(cmp(A, Inf, ISD::SETULT));
      return SDValue();
    default:
      return SDValue();
    }
  }

  if (C->isZero()) {
    SDValue B = bitsOf(X);
    switch (CC) {
    case ISD::SETOEQ: return done(cmp(magOf(X), Zero, ISD::SETEQ));
    case ISD::SETONE: return done(inRange(magOf(X), APInt(W, 1), Inf));
    case ISD::SETOGT: return done(inRange(B, APInt(W, 1), Inf));
    case ISD::SETOLT: return done(inRange(B, Sign + 1, Sign | Inf));
    case ISD::SETOGE:
      return done(either(cmp(B, Inf, ISD::SETULE), cmp(B, Sign, ISD::SETEQ)));
    case ISD::SETOLE:
      return done(either(inRange(B, Sign, Sign | Inf),
                         cmp(B, Zero, ISD::SETEQ)));
    default:
      return SDValue();
    }
  }

  if (CC == ISD::SETOEQ)
    return done(cmp(bitsOf(X), CB, ISD::SETEQ));
  return SDValue();
}

SDValue
W65816TargetLowering::PerformDAGCombine(SDNode *N,
                                        DAGCombinerInfo &DCI) const {
  if (N->getOpcode() == ISD::SETCC)
    return combineFPSetCCConst(N, DCI.DAG);
  // (shl i32 X, K) -> chain of K (add x, x) for small K.  After type
  // legalisation the i32 add splits via ADDC/ADDE pseudos which expand
  // to native ASL/ROL + carry-chain — much cheaper than the type-
  // legaliser's SHL_PARTS expansion which uses our 3-insn SRL15A trick
  // to compute the bit crossing the half boundary.  Each ADD expands to
  // ~10 insns; SHL_PARTS expansion is ~26 for K=1, ~33 for K=2, ~34 for
  // K=3.  ADD-chain wins at K<=2 and breaks even at K=3 — cap at K=2.
  // `x*N` (which the combiner canonicalises pow-of-2 muls to `x<<K`)
  // benefits the most.  i16 SHL by 1..15 has dedicated ASLA16 patterns
  // already, so we restrict the rewrite to i32+.
  // (shl i32 X, K) -> ADD chain for small K — but only when i32 is
  // ILLEGAL (i.e., gets type-split into i16 halves).  When i32 is a
  // legal type (Wide32 reg class for ptr32 mode), the rewrite cycles
  // against LLVM's generic `(add x, x) -> (shl x, 1)` combine in the
  // i64 → 2 i32 split path, hanging the legalizer.
  // STORE / LOAD with ConstantSDNode ptr (e.g. `*(volatile uint8*)0xC035 = v`):
  // wrap the immediate in a W65816ISD::WRAPPER (using a TargetGlobalAddress-
  // like marker would be cleaner but we lack the symbol table).  Re-issue
  // the store/load with the same ptr but the constant marked TargetConstant
  // — TargetConstant is opaque to LowerI32Constant, so it survives intact
  // to ISel, where the existing tablegen pattern
  //   `(store Acc8, (iPTR imm)) -> STA8long`
  // matches (`imm` accepts both Constant and TargetConstant).  4 B / 6 cyc
  // bank-explicit `sta long` instead of 16 B / 30 cyc [dp],Y.
  // Wide32-of-Wrapper-with-zero-hi → i16 Wrapper.  Under p:32:16,
  // LowerGlobalAddress builds GlobalAddress as a Wide32 reg pair
  // `(REG_SEQUENCE Wrapper(off_i16), 0_i16)`.  Stores/loads against
  // this Wide32 ptr fall to the heavy [dp],Y path (16 B / 30 cyc)
  // even when the bank half is the constant 0 — we want the cheap
  // DBR-relative `sta g` / `lda g` (3 B / 5 cyc).  Detect the shape
  // and recombine the ptr to its 16-bit form so the existing
  // tablegen `(store v, (Wrapper tglob))` → STAabs / `(load (Wrapper
  // tglob))` → LDAabs patterns fire.  Crucially, this is correct
  // ONLY when bank=0 — under GS/OS Loader, DBR is set to our bank
  // by crt0Gsos, so DBR-relative addressing reaches the same global.
  // Returns either an i16 Wrapper (drop into i16 STAabs/LDAabs pattern)
  // or a TargetConstant:i32 (for const-addr i16 stores so the timm
  // pattern fires and produces STAabs).  TargetConstant — not regular
  // Constant — because LowerI32Constant only matches ISD::Constant; if
  // we returned a fresh ConstantSDNode it would re-fire LowerI32Constant
  // and produce another Wide32 REG_SEQUENCE → infinite combine loop.
  auto unwrapWide32WithZeroHi = [&](SDValue Ptr) -> SDValue {
    if (Ptr.getValueType() != MVT::i32) return SDValue();
    if (!Ptr.getNode()->isMachineOpcode()) return SDValue();
    if (Ptr.getMachineOpcode() != TargetOpcode::REG_SEQUENCE)
      return SDValue();
    SDValue Lo, Hi;
    for (unsigned i = 1; i + 1 < Ptr.getNumOperands(); i += 2) {
      auto *CIdx = dyn_cast<ConstantSDNode>(Ptr.getOperand(i + 1));
      if (!CIdx) continue;
      if (CIdx->getZExtValue() == llvm::sub_lo) Lo = Ptr.getOperand(i);
      else if (CIdx->getZExtValue() == llvm::sub_hi) Hi = Ptr.getOperand(i);
    }
    if (!Lo || !Hi) return SDValue();
    auto *HiC = dyn_cast<ConstantSDNode>(Hi);
    if (!HiC || HiC->getZExtValue() != 0) return SDValue();
    if (Lo.getOpcode() == W65816ISD::Wrapper) return Lo;
    if (auto *LoC = dyn_cast<ConstantSDNode>(Lo)) {
      // Recombine into a TargetConstant:i32 so the `(store v, (iPTR
      // timm))` STAabs pattern fires.  Returning an i16 Constant
      // would create a malformed STORE node (Ptr type mismatch) and
      // returning a regular Constant:i32 would re-trigger
      // LowerI32Constant.
      return DCI.DAG.getTargetConstant(LoC->getZExtValue(), SDLoc(Ptr),
                                       MVT::i32);
    }
    return SDValue();
  };
  if (N->getOpcode() == ISD::STORE) {
    auto *St = cast<StoreSDNode>(N);
    EVT MemVT = St->getMemoryVT();
    SDValue Ptr = St->getBasePtr();
    // Skip i32 stores — LowerStore's i32 path has its own Wide32-zero-hi
    // const-addr fast path that emits two i16 stores at separate
    // TargetConstant addrs.  Unwrapping here would short-circuit that
    // and produce a malformed ADD(TargetConstant, Constant) when the
    // hi-half store needs Ptr+2.
    if (MemVT != MVT::i32) {
      if (SDValue I16Ptr = unwrapWide32WithZeroHi(Ptr)) {
        SelectionDAG &DAG = DCI.DAG;
        SDLoc DL(N);
        return DAG.getTruncStore(St->getChain(), DL, St->getValue(), I16Ptr,
                                 MemVT, St->getMemOperand());
      }
      // A global plus an i16 index whose IR pointer LowerStore could not
      // use (the LOAD side below is the same).
      SDValue Sym, Idx;
      if ((MemVT == MVT::i16 || MemVT == MVT::i8) &&
          matchWrapperIndex(DCI.DAG, SDLoc(N), Ptr, Sym, Idx)) {
        SelectionDAG &DAG = DCI.DAG;
        SDLoc DL(N);
        // STA8absX copies $a at i16 width (M=0); the SEP wraps narrow it.
        SDValue Val = St->getValue();
        if (Val.getValueType() == MVT::i8)
          Val = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i16, Val);
        return emitGlobalIndexStore(DAG, DL, St->getChain(), Val, Sym, Idx,
                                    MemVT == MVT::i8 ? W65816::STA8absX
                                                     : W65816::STA_AbsX);
      }
    }
    // i8 const-addr → STA8long (timm pattern); i16 const-addr →
    // STAabs (timm pattern, DBR-relative).  Wrap as TargetConstant so
    // LowerI32Constant doesn't re-enter and break the const-pattern
    // match.  i32 stores split into 2 i16 stores via LowerStore so they
    // come back through this combine as MemVT==i16.
    if (MemVT != MVT::i8 && MemVT != MVT::i16) return SDValue();
    if (auto *C = dyn_cast<ConstantSDNode>(Ptr)) {
      SelectionDAG &DAG = DCI.DAG;
      SDLoc DL(N);
      SDValue NewPtr = DAG.getTargetConstant(C->getZExtValue(), DL,
                                             Ptr.getValueType());
      return DAG.getTruncStore(St->getChain(), DL, St->getValue(), NewPtr,
                               MemVT, St->getMemOperand());
    }
  }
  if (N->getOpcode() == ISD::LOAD) {
    auto *Ld = cast<LoadSDNode>(N);
    EVT MemVT = Ld->getMemoryVT();
    EVT VT = Ld->getValueType(0);
    SDValue Ptr = Ld->getBasePtr();
    // Wide32-of-Wrapper-with-zero-hi → i16 Wrapper (companion to the
    // STORE side just above).  Lets `(load (Wrapper g))` → LDAabs fire.
    // Skip i32 loads — LowerLoad's i32 path does its own Ptr+2 ADD
    // arithmetic and would choke on a TargetConstant unwrap result.
    if (MemVT != MVT::i32) {
      if (SDValue I16Ptr = unwrapWide32WithZeroHi(Ptr)) {
        SelectionDAG &DAG = DCI.DAG;
        SDLoc DL(N);
        return DAG.getExtLoad(Ld->getExtensionType(), DL, VT,
                              Ld->getChain(), I16Ptr, MemVT,
                              Ld->getMemOperand());
      }
      // Global+i16-idx fast path: Ptr is the REG_SEQUENCE LowerI32Bin made
      // of (add (Wrapper sym), idx).  `lda sym,x` saves ~45 bytes / ~70 cyc
      // against the 24-bit [dp],Y deref, under the data-bank invariant (DBR
      // = global's bank).
      SDValue Sym, Idx;
      if ((MemVT == MVT::i16 || MemVT == MVT::i8) &&
          matchWrapperIndex(DCI.DAG, SDLoc(N), Ptr, Sym, Idx)) {
        SelectionDAG &DAG = DCI.DAG;
        SDLoc DL(N);
        SDValue ToX = DAG.getCopyToReg(Ld->getChain(), DL, W65816::X, Idx,
                                       SDValue());
        SDNode *Lda = DAG.getMachineNode(
            MemVT == MVT::i8 ? W65816::LDA8absX : W65816::LDA_AbsX, DL,
            DAG.getVTList(MVT::Other, MVT::Glue), {Sym, ToX, ToX.getValue(1)});
        SDValue LdaChain = SDValue(Lda, 0);
        SDValue LdaGlue  = SDValue(Lda, 1);
        // Read A as the original LOAD's result VT directly.  For
        // i8 LOAD with i8 VT: read i8.  For i8 LOAD with i16 VT
        // (zext/sext): read i16 (high byte is whatever was in $a
        // before — wrong for zext, fine for sext, depends on the
        // M=8 LDA behavior).  M=8 LDA only writes the low byte of
        // $a, leaving the high byte intact.  Safe wrt liveness
        // because we're reading $a immediately after SEP/REP
        // around the load, but the high byte is now whatever
        // pre-LDA value $a held — for zext we must mask it.
        SDValue Val = DAG.getCopyFromReg(LdaChain, DL, W65816::A,
                                         VT, LdaGlue);
        SDValue Chain2 = Val.getValue(1);
        if (MemVT == MVT::i8 && VT == MVT::i16) {
          if (Ld->getExtensionType() == ISD::ZEXTLOAD) {
            Val = DAG.getNode(ISD::AND, DL, MVT::i16, Val,
                              DAG.getConstant(0xFF, DL, MVT::i16));
          } else if (Ld->getExtensionType() == ISD::SEXTLOAD) {
            Val = DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i16,
                              Val, DAG.getValueType(MVT::i8));
          }
          // EXTLOAD: high byte don't-care, leave alone.
        }
        return DAG.getMergeValues({Val, Chain2}, DL);
      }
    }
    // Only the i8 const-addr path has dedicated tablegen patterns
    // (LDA8long); skip i16 const-addr loads (no LDAabs imm pattern)
    // and i32 (would re-fire on the same node with different shape).
    if (MemVT != MVT::i8 || (VT != MVT::i8 && VT != MVT::i16))
      return SDValue();
    if (auto *C = dyn_cast<ConstantSDNode>(Ptr)) {
      SelectionDAG &DAG = DCI.DAG;
      SDLoc DL(N);
      SDValue NewPtr = DAG.getTargetConstant(C->getZExtValue(), DL,
                                             Ptr.getValueType());
      return DAG.getExtLoad(Ld->getExtensionType(), DL, VT,
                            Ld->getChain(), NewPtr, MemVT,
                            Ld->getMemOperand());
    }
  }

  if (N->getOpcode() == ISD::SHL && N->getValueType(0).getSizeInBits() >= 32 &&
      !isTypeLegal(N->getValueType(0))) {
    if (auto *C = dyn_cast<ConstantSDNode>(N->getOperand(1))) {
      uint64_t K = C->getZExtValue();
      if (K >= 1 && K <= 2) {
        SelectionDAG &DAG = DCI.DAG;
        SDValue X = N->getOperand(0);
        SDLoc DL(N);
        EVT VT = N->getValueType(0);
        SDValue R = X;
        for (uint64_t i = 0; i < K; ++i)
          R = DAG.getNode(ISD::ADD, DL, VT, R, R);
        return R;
      }
    }
  }

  return SDValue();
}

// Custom-lowering for ISD::MUL i32.  When both operands are ZEXT from
// i16 (or provably have high 16 bits = 0), emit a libcall to
// __umulhisi3 (16x16 -> 32) instead of the heavier __mulsi3 (32x32 ->
// 32).  Saves the 32-bit arg marshaling AND the 32-bit accumulator
// math inside the libcall — roughly equivalent to Calypsi 5.16's
// `_Mul16`.  Falls through to the standard __mulsi3 libcall otherwise.
SDValue W65816TargetLowering::LowerMUL_I32(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  EVT VT = Op.getValueType();
  assert(VT == MVT::i32 && "LowerMUL_I32 expects i32");
  SDValue Lhs = Op.getOperand(0);
  SDValue Rhs = Op.getOperand(1);

  auto narrowToI16 = [&](SDValue V) -> SDValue {
    // Explicit zext-from-i16 (the IR-level form, before SDAG flattening).
    if (V.getOpcode() == ISD::ZERO_EXTEND &&
        V.getOperand(0).getValueType() == MVT::i16)
      return V.getOperand(0);
    // ANY_EXTEND-from-i16 is also fine since multiplication of the low
    // 16 bits gives the same 32-bit result whatever the high bits were.
    if (V.getOpcode() == ISD::ANY_EXTEND &&
        V.getOperand(0).getValueType() == MVT::i16)
      return V.getOperand(0);
    // High 16 bits provably zero?
    KnownBits K = DAG.computeKnownBits(V);
    if (K.countMinLeadingZeros() >= 16)
      return DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, V);
    return SDValue();
  };

  // W65816_DISABLE_MUL_SHIFT_ADD turns off both reductions below.
  static const bool Reduce = !getenv("W65816_DISABLE_MUL_SHIFT_ADD");

  // A product known to fit 16 bits is its low word: the multiply runs in
  // 16 bits (shifts and adds for a constant, else the __mulhi3 call) and
  // is zero-extended.  `sim->spr[idx]`'s byte offset, a u8 index times a
  // 6-byte record, called __umulhisi3 on every access.
  if (Reduce && DAG.computeKnownBits(Op).countMinLeadingZeros() >= 16) {
    SDValue LoL = lowWord(DAG, DL, Lhs);
    SDValue Lo;
    if (auto *CN = dyn_cast<ConstantSDNode>(Rhs))
      Lo = mulConst16(DAG, DL, LoL, CN->getZExtValue());
    else
      Lo = DAG.getNode(ISD::MUL, DL, MVT::i16, LoL, lowWord(DAG, DL, Rhs));
    return buildWide32(DAG, DL, Lo, DAG.getConstant(0, DL, MVT::i16));
  }

  SDValue A = narrowToI16(Lhs);
  SDValue B = narrowToI16(Rhs);

  // Mul-by-constant strength reduction: a constant of at most two signed
  // digits, 2^N +- 2^M (3, 5, 6, 7, 9, 10, 12, 15, 24, 33, ...), is one
  // i32 add or subtract of two inlined shifts -- against a __mulsi3 call.
  // djb2Hash's `h * 33` = (h << 5) + h.  Two 16-bit operands keep
  // __umulhisi3, whose table lookup for small values is about as quick.
  if (auto *CN = dyn_cast<ConstantSDNode>(Rhs))
    if (Reduce && !(A && B))
      if (SDValue R = mulConstShiftAdd(DAG, DL, MVT::i32, Lhs,
                                       CN->getZExtValue(), 2))
        return R;

  if (A && B) {
    TargetLowering::ArgListTy Args;
    Args.push_back({A, Type::getInt16Ty(*DAG.getContext())});
    Args.push_back({B, Type::getInt16Ty(*DAG.getContext())});
    SDValue Callee = DAG.getExternalSymbol(
        "__umulhisi3", getPointerTy(DAG.getDataLayout()));
    TargetLowering::CallLoweringInfo CLI(DAG);
    CLI.setDebugLoc(DL)
        .setChain(DAG.getEntryNode())
        .setLibCallee(CallingConv::C,
                      Type::getInt32Ty(*DAG.getContext()),
                      Callee, std::move(Args));
    auto [Ret, Chain] = LowerCallTo(CLI);
    return Ret;
  }

  // Fall back to the standard __mulsi3 libcall.
  TargetLowering::ArgListTy Args;
  Args.push_back({Lhs, Type::getInt32Ty(*DAG.getContext())});
  Args.push_back({Rhs, Type::getInt32Ty(*DAG.getContext())});
  SDValue Callee = DAG.getExternalSymbol(
      "__mulsi3", getPointerTy(DAG.getDataLayout()));
  TargetLowering::CallLoweringInfo CLI(DAG);
  CLI.setDebugLoc(DL)
      .setChain(DAG.getEntryNode())
      .setLibCallee(CallingConv::C,
                    Type::getInt32Ty(*DAG.getContext()),
                    Callee, std::move(Args));
  auto [Ret, Chain] = LowerCallTo(CLI);
  return Ret;
}

// Map a W65816CC code to the matching Bxx opcode.
static unsigned getBranchOpcodeForCC(unsigned CC) {
  switch (CC) {
  case W65816CC::COND_EQ: return W65816::BEQ;
  case W65816CC::COND_NE: return W65816::BNE;
  case W65816CC::COND_HS: return W65816::BCS;
  case W65816CC::COND_LO: return W65816::BCC;
  case W65816CC::COND_MI: return W65816::BMI;
  case W65816CC::COND_PL: return W65816::BPL;
  case W65816CC::COND_VS: return W65816::BVS;
  case W65816CC::COND_VC: return W65816::BVC;
  }
  llvm_unreachable("invalid W65816 condition code");
}

// For multi-branch CCs, return the (branchA, branchB, BothMeanTrue) tuple.
// branchA is tested first; if it takes, we go to TrueBB if BothMeanTrue
// (i.e. both branches are "take if true"), otherwise to FalseBB.  branchB
// is tested next with the same semantic.
//
//   GT  : (BPL && BNE) → BEQ FalseBB; BPL TrueBB; fall-through FalseBB
//   LE  : (BMI || BEQ) → BEQ TrueBB;  BMI TrueBB;  fall-through FalseBB
//   HI  : (BCS && BNE) → BEQ FalseBB; BCS TrueBB; fall-through FalseBB
//   LS  : (BCC || BEQ) → BEQ TrueBB;  BCC TrueBB;  fall-through FalseBB
struct MultiBranch {
  unsigned First, Second;
  bool FirstToTrue, SecondToTrue;
};
static MultiBranch getMultiBranch(unsigned CC) {
  switch (CC) {
  case W65816CC::COND_GT_MB:
    return {W65816::BEQ, W65816::BPL, false, true};
  case W65816CC::COND_LE_MB:
    return {W65816::BEQ, W65816::BMI, true, true};
  case W65816CC::COND_HI_MB:
    return {W65816::BEQ, W65816::BCS, false, true};
  case W65816CC::COND_LS_MB:
    return {W65816::BEQ, W65816::BCC, true, true};
  }
  llvm_unreachable("not a multi-branch CC");
}

// Emit a two-Acc16 binary op as STAfi src2; OPfi dst, src1.  Allocates
// a fresh 2-byte stack slot per call.  For CMP (HasOut=false) there's
// no destination register, just the two src operands.  Always spill
// the SECOND operand so non-commutative ops (sub, cmp) compute
// src1 OP src2 correctly via OPfi (which gives src1 OP load(spill)).
static MachineBasicBlock *
emitRROp(MachineInstr &MI, MachineBasicBlock *BB, unsigned StoreOp,
         unsigned OpFI, bool HasOut) {
  MachineFunction *MF = BB->getParent();
  const W65816Subtarget &STI = MF->getSubtarget<W65816Subtarget>();
  const W65816InstrInfo &TII = *STI.getInstrInfo();
  DebugLoc DL = MI.getDebugLoc();

  int FI = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                /*isSpillSlot=*/true);

  unsigned LhsIdx = HasOut ? 1 : 0;
  unsigned RhsIdx = HasOut ? 2 : 1;
  Register Src1 = MI.getOperand(LhsIdx).getReg();
  Register Src2 = MI.getOperand(RhsIdx).getReg();

  // Spill src2 (the rhs).  Then OPfi computes src1 OP load(spill).
  BuildMI(*BB, MI.getIterator(), DL, TII.get(StoreOp))
      .addReg(Src2)
      .addFrameIndex(FI)
      .addImm(0);

  if (HasOut) {
    Register Dst = MI.getOperand(0).getReg();
    BuildMI(*BB, MI.getIterator(), DL, TII.get(OpFI), Dst)
        .addReg(Src1)
        .addFrameIndex(FI)
        .addImm(0);
  } else {
    BuildMI(*BB, MI.getIterator(), DL, TII.get(OpFI))
        .addReg(Src1)
        .addFrameIndex(FI)
        .addImm(0);
  }

  MI.eraseFromParent();
  return BB;
}

// The `[dp],Y` access a pointer-load pseudo expands to.  A volatile byte
// load gets the atomic 8-bit LDB_DPIndLongY: the usual 16-bit load + mask
// also reads address+1, a phantom read of the next register when the
// pointer is I/O.  Everything else keeps the cheaper 16-bit LDA.
static bool isVolatileByteLoad(const MachineInstr &MI) {
  for (const MachineMemOperand *MMO : MI.memoperands())
    if (MMO->isLoad() && MMO->isVolatile() &&
        MMO->getSize() == LocationSize::precise(1))
      return true;
  return false;
}
static unsigned ptrLoadOpcode(const MachineInstr &MI) {
  return isVolatileByteLoad(MI) ? W65816::LDB_DPIndLongY
                                : W65816::LDA_DPIndLongY;
}

MachineBasicBlock *
W65816TargetLowering::EmitInstrWithCustomInserter(MachineInstr &MI,
                                                  MachineBasicBlock *BB) const {
  // The only opcode we currently emit with usesCustomInserter=1 is
  // SELECT_CC16.  Expand it into a diamond CFG with a PHI.  For
  // single-branch CCs:
  //
  //   thisMBB:
  //     ... CMP already emitted ...
  //     Bxx sinkMBB        ; branch to "true" path
  //     ; fall through to copy0MBB
  //   copy0MBB:
  //     ; (no instructions; PHI picks fval here)
  //   sinkMBB:
  //     dst = PHI [tval, thisMBB], [fval, copy0MBB]
  //
  // For multi-branch CCs (GT/LE/UGT/ULE without const RHS, where a
  // single Bxx isn't enough), insert two branches.  Both target either
  // sinkMBB or copy0MBB depending on the condition.
  switch (MI.getOpcode()) {
  default:
    llvm_unreachable("unexpected instruction in EmitInstrWithCustomInserter");
  case W65816::ADD_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::ADCfi, /*HasOut=*/true);
  case W65816::SUB_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::SBCfi, /*HasOut=*/true);
  // Carry-chain variants for the hi half of an i32 split.  STAfi doesn't
  // touch P, so the carry from the previous addc/adde survives the
  // spill and is consumed by ADCEfi/SBCEfi below.
  case W65816::ADDE_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::ADCEfi, /*HasOut=*/true);
  case W65816::SUBE_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::SBCEfi, /*HasOut=*/true);
  case W65816::AND_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::ANDfi, /*HasOut=*/true);
  case W65816::ORA_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::ORAfi, /*HasOut=*/true);
  case W65816::EOR_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::EORfi, /*HasOut=*/true);
  case W65816::CMP_RR:
    return emitRROp(MI, BB, W65816::STAfi, W65816::CMPfi, /*HasOut=*/false);
  case W65816::LDAptr32:
  case W65816::STAptr32:
  case W65816::STBptr32: {
    // Same shape as the i16 LDAptr/STAptr/STBptr inserter, but the
    // pointer is a Wide32 register pair: sub_lo carries the low 16
    // bits of the address, sub_hi carries the bank byte in its low
    // half (high half is pad, ORCA convention).  Stage at $E0..$E2,
    // then [dp],Y addresses the right bank without forcing 0.
    //
    // MI-level peephole: if the Wide32 ptr is the sole user of a
    // `REG_SEQUENCE(ADCi16imm BaseLo K, sub_lo, ADCEi16imm BaseHi 0,
    // sub_hi)` chain (= `(add Wide32, K)` after ISel), peel the
    // offset and pass K via the Y register on the `[dp],Y` deref.
    // Saves ~3 instructions per access (the CLC/ADC/ADC carry chain).
    // The bank-wrap caveat from LDAptr32Off applies: Y addition does
    // NOT propagate beyond 16 bits, so the target object must not
    // span a bank boundary (true for malloc'd / globally-allocated
    // ptr32 objects; struct sizeof is far below 64KB).
    //
    // Doing this here rather than in LowerLoad / a SDAG combine avoids
    // the JSON-tokenizer + BST + sprintf smoke regressions those paths
    // tripped — the rewrites perturbed SDAG scheduling in ways that
    // bisection couldn't pin down.  At MI level, the rewrite is
    // structural: ADCi16imm/ADCEi16imm become dead and get DCE'd.
    //
    // Dead unless ptr32 mode is active (LowerLoad/LowerStore are gated
    // on i32 address type).
    MachineFunction *MF = BB->getParent();
    const W65816Subtarget &STI = MF->getSubtarget<W65816Subtarget>();
    const W65816InstrInfo &TII = *STI.getInstrInfo();
    MachineRegisterInfo &MRI = MF->getRegInfo();
    DebugLoc DL = MI.getDebugLoc();
    bool IsLoad = MI.getOpcode() == W65816::LDAptr32;
    bool IsByteStore = MI.getOpcode() == W65816::STBptr32;
    Register Ptr = MI.getOperand(IsLoad ? 1 : 1).getReg();
    // Try the ADC-chain peel.  We need:
    //   1. Ptr has exactly one use (this MI) — else other users still
    //      need the full computed Wide32, no net win.
    //   2. Ptr was defined by a REG_SEQUENCE.
    //   3. Sub_lo source is ADCi16imm BaseLoReg KLo.
    //   4. Sub_hi source is ADCEi16imm BaseHiReg 0.
    //   5. KLo > 0 and KLo fits 16-bit unsigned.
    Register PeelBaseLo, PeelBaseHi;
    int64_t PeelOff = 0;
    MachineInstr *DeadLoDef = nullptr;
    MachineInstr *DeadHiDef = nullptr;
    MachineInstr *DeadPtrDef = nullptr;
    SmallVector<MachineInstr *, 4> ExtraChainDeads;
    if (IsLoad && MRI.hasOneUse(Ptr)) {
      MachineInstr *PtrDef = MRI.getUniqueVRegDef(Ptr);
      if (PtrDef && PtrDef->getOpcode() == TargetOpcode::REG_SEQUENCE) {
        Register SubLoReg, SubHiReg;
        for (unsigned i = 1, e = PtrDef->getNumOperands(); i + 1 < e; i += 2) {
          unsigned SubIdx = PtrDef->getOperand(i + 1).getImm();
          Register R = PtrDef->getOperand(i).getReg();
          if (SubIdx == llvm::sub_lo) SubLoReg = R;
          else if (SubIdx == llvm::sub_hi) SubHiReg = R;
        }
        MachineInstr *LoDef = SubLoReg ? MRI.getUniqueVRegDef(SubLoReg)
                                       : nullptr;
        MachineInstr *HiDef = SubHiReg ? MRI.getUniqueVRegDef(SubHiReg)
                                       : nullptr;
        // We don't require SubLoReg/SubHiReg to be single-use: an
        // ADCi16imm result CSE'd across multiple users (e.g., `L+K`
        // also used as input to `(L+K)+M`) is fine — peeling THIS load
        // doesn't kill the original ADC chain (other users still need
        // it).  We only erase the chain if it's all single-use end-to-end.
        bool OuterSingleUse =
            MRI.hasOneUse(SubLoReg) && MRI.hasOneUse(SubHiReg);
        if (LoDef && HiDef &&
            LoDef->getOpcode() == W65816::ADCi16imm &&
            HiDef->getOpcode() == W65816::ADCEi16imm &&
            LoDef->getOperand(2).isImm() && HiDef->getOperand(2).isImm() &&
            // ADCi16imm and ADCEi16imm must be in the same MBB so we
            // can verify nothing clobbers $p between them.
            LoDef->getParent() == HiDef->getParent()) {
          // Walk forward from LoDef to HiDef.  If any instr between
          // them defines $p, the ADCE reads a tampered carry and our
          // simple substitution would change semantics.
          bool PChainOK = true;
          for (auto It = std::next(LoDef->getIterator());
               It != HiDef->getIterator() && PChainOK; ++It) {
            for (const MachineOperand &MO : It->operands()) {
              if (MO.isReg() && MO.getReg() == W65816::P &&
                  MO.isDef() && !MO.isDead()) {
                PChainOK = false;
                break;
              }
            }
          }
          int64_t KLo = LoDef->getOperand(2).getImm();
          int64_t KHi = HiDef->getOperand(2).getImm();
          Register CandLo = LoDef->getOperand(1).getReg();
          Register CandHi = HiDef->getOperand(1).getReg();
          // Accept a vreg that's `COPY <phys-reg>` for any of the
          // arg/accumulator/index physregs.  This catches both incoming
          // function args ($a/$x at entry) AND values that came from
          // a preceding load (where the result was COPYed off $a).
          auto isFromArgCopy = [&](Register R) -> bool {
            if (!R.isVirtual()) return false;
            MachineInstr *Def = MRI.getUniqueVRegDef(R);
            if (!Def || !Def->isCopy()) return false;
            const MachineOperand &Src = Def->getOperand(1);
            if (!Src.isReg() || !Src.getReg().isPhysical()) return false;
            unsigned P = Src.getReg();
            return P == W65816::A || P == W65816::X || P == W65816::Y;
          };
          // A vreg is "from a fixed (caller-pushed) stack arg" if its
          // unique def is LDAfi against a fixed FrameIndex (negative
          // index in MachineFrameInfo).  Caller-pushed args live in
          // immutable slots, so reading them later is value-equivalent
          // to reading them at function entry.
          auto isFromFixedArgSlot = [&](Register R) -> bool {
            if (!R.isVirtual()) return false;
            MachineInstr *Def = MRI.getUniqueVRegDef(R);
            if (!Def || Def->getOpcode() != W65816::LDAfi) return false;
            const MachineOperand &FIOp = Def->getOperand(1);
            if (!FIOp.isFI()) return false;
            int FI = FIOp.getIndex();
            const MachineFrameInfo &MFI = MF->getFrameInfo();
            return MFI.isFixedObjectIndex(FI);
          };
          auto isFromArg = [&](Register R) -> bool {
            if (isFromArgCopy(R)) return true;
            if (isFromFixedArgSlot(R)) return true;
            if (!R.isVirtual()) return false;
            MachineInstr *Def = MRI.getUniqueVRegDef(R);
            if (!Def || !Def->isCopy()) return false;
            const MachineOperand &Src = Def->getOperand(1);
            if (!Src.isReg() || !Src.getReg().isVirtual()) return false;
            return isFromArgCopy(Src.getReg()) ||
                   isFromFixedArgSlot(Src.getReg());
          };
          // Recursive walk: nested ADC chains arise from i32-LOAD split
          // (high half loads at `Ptr+2`, where `Ptr` is itself `arg+K`).
          // Walk back, accumulating offset, until we reach an arg-base
          // OR exhaust the chain.
          //
          // We allow inner ADC results to have multiple users — this
          // happens when the SDAG CSEs `L+K` and reuses it as input to
          // `(L+K)+M`.  In that case, peeling THIS load doesn't kill
          // the inner ADC chain (other users still need it), so we
          // don't erase those inner Ms.  Only the outer-most chain
          // (single-use) and PtrDef are erased.
          //
          // Bisecting: try peeling whenever the chain reaches a
          // "stable" base — args, fixed-arg-slot loads, OR any vreg
          // (widest).  Wider gates have historically tripped a
          // FrameLowering-related smoke regression in sprintf.
          int64_t Off = KLo;
          bool ChainOK = (PChainOK && KHi == 0 && KLo > 0 && KLo <= 0xFFFF);
          // Cap on chain walks (avoid pathological deep chains).
          unsigned MaxChainDepth = 8;
          // Track per-layer "all single-use" status — only erase layers
          // up to the first non-single-use one.
          unsigned SingleUseLayers = OuterSingleUse ? 1 : 0;
          SmallVector<MachineInstr *, 6> ChainDeads;
          if (OuterSingleUse) {
            ChainDeads.push_back(LoDef);
            ChainDeads.push_back(HiDef);
          }
          // Narrow gate: walk back only until we reach an arg-base or
          // arg-slot base.  A truly wide gate (peel any chain regardless
          // of base) makes Lua ~+0.85% LARGER because each peel adds 4B
          // of stack-slot staging that exceeds the carry-chain savings
          // for deep-chain cases.  Tested 2026-05-25.
          while (ChainOK && MaxChainDepth-- > 0 &&
                 (!isFromArg(CandLo) || !isFromArg(CandHi))) {
            if (!CandLo.isVirtual() || !CandHi.isVirtual()) {
              ChainOK = false; break;
            }
            MachineInstr *InnerLo = MRI.getUniqueVRegDef(CandLo);
            MachineInstr *InnerHi = MRI.getUniqueVRegDef(CandHi);
            if (!InnerLo || !InnerHi ||
                InnerLo->getOpcode() != W65816::ADCi16imm ||
                InnerHi->getOpcode() != W65816::ADCEi16imm ||
                !InnerLo->getOperand(2).isImm() ||
                !InnerHi->getOperand(2).isImm() ||
                InnerLo->getParent() != InnerHi->getParent()) {
              ChainOK = false; break;
            }
            bool InnerSingleUse = MRI.hasOneUse(CandLo) && MRI.hasOneUse(CandHi);
            bool InnerPOK = true;
            for (auto It = std::next(InnerLo->getIterator());
                 It != InnerHi->getIterator() && InnerPOK; ++It) {
              for (const MachineOperand &MO : It->operands()) {
                if (MO.isReg() && MO.getReg() == W65816::P &&
                    MO.isDef() && !MO.isDead()) {
                  InnerPOK = false; break;
                }
              }
            }
            if (!InnerPOK) { ChainOK = false; break; }
            int64_t InnerKLo = InnerLo->getOperand(2).getImm();
            int64_t InnerKHi = InnerHi->getOperand(2).getImm();
            if (InnerKHi != 0) { ChainOK = false; break; }
            int64_t NewOff = Off + InnerKLo;
            if (NewOff > 0xFFFF) { ChainOK = false; break; }
            Off = NewOff;
            CandLo = InnerLo->getOperand(1).getReg();
            CandHi = InnerHi->getOperand(1).getReg();
            // Track whether this inner layer is erasable (all-single-use
            // from outer through here).
            if (InnerSingleUse && SingleUseLayers ==
                ChainDeads.size() / 2) {
              SingleUseLayers++;
              ChainDeads.push_back(InnerLo);
              ChainDeads.push_back(InnerHi);
            }
            // Even if not single-use, we keep walking back — the peel
            // is still correct (just doesn't kill the inner chain).
          }
          if (ChainOK && Off > 0 && Off <= 0xFFFF &&
              isFromArg(CandLo) && isFromArg(CandHi)) {
            PeelBaseLo = CandLo;
            PeelBaseHi = CandHi;
            PeelOff = Off;
            DeadPtrDef = PtrDef;
            // Only erase the ADC chain if it's all-single-use end to
            // end.  Otherwise leave it alive — other users need it.
            if (OuterSingleUse) {
              DeadLoDef = LoDef;
              DeadHiDef = HiDef;
              for (unsigned i = 2; i < ChainDeads.size(); ++i)
                ExtraChainDeads.push_back(ChainDeads[i]);
            }
          }
        }
      }
    }
    // Layer 2 fast path: -w65816-dbr-safe-ptrs assumes the bank byte
    // matches DBR, letting us skip $E0/$E2 staging entirely.  Emit just
    // a STAfi of sub_lo and an LDAfi_indY/STAfi_indY deref via the
    // 16-bit stack-rel-indirect-Y opcode (0xB3 / 0x93).  ~4 instr per
    // deref saved vs the heavy [dp],Y indirect-long path.
    // (Not for a volatile byte load: `lda (sr,s),y` is 16-bit too.)
    if (DbrSafePtrs && !(IsLoad && isVolatileByteLoad(MI))) {
      Register PtrLo = MRI.createVirtualRegister(&W65816::Wide16RegClass);
      if (PeelOff) {
        BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrLo)
            .addReg(PeelBaseLo);
      } else {
        BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrLo)
            .addReg(Ptr, (RegState)0, llvm::sub_lo);
      }
      int FILo = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                      /*isSpillSlot=*/false);
      BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
          .addReg(PtrLo).addFrameIndex(FILo).addImm(0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(PeelOff);
      if (IsLoad) {
        Register Dst = MI.getOperand(0).getReg();
        // LDAfi_indY $dst, FILo — PEI resolves to LDA (FILo,S),Y.
        BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi_indY),
                W65816::A).addFrameIndex(FILo).addImm(0);
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(TargetOpcode::COPY), Dst).addReg(W65816::A);
      } else {
        Register Val = MI.getOperand(0).getReg();
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(TargetOpcode::COPY), W65816::A).addReg(Val);
        // Byte store: one atomic STA8fi_indY pseudo (eliminateFrameIndex
        // adds the SEP/REP wrap post-RA) — see STA8fi_indY in the .td.
        // Emitting SEP/STAfi_indY/REP as three MIs let the -O0 fast RA
        // wedge a 16-bit reload into the M=8 window.
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(IsByteStore ? W65816::STA8fi_indY
                                    : W65816::STAfi_indY))
            .addReg(W65816::A).addFrameIndex(FILo).addImm(0);
      }
      MI.eraseFromParent();
      if (DeadPtrDef) DeadPtrDef->eraseFromParent();
      if (DeadLoDef)  DeadLoDef->eraseFromParent();
      if (DeadHiDef)  DeadHiDef->eraseFromParent();
      for (MachineInstr *D : ExtraChainDeads) D->eraseFromParent();
      return BB;
    }

    // Extract the i16 sub-halves of the Wide32 ptr.  At custom-inserter
    // time Ptr is still a virtual register, so `TRI.getSubReg` won't
    // work (it's physreg-only).  Use COPY-with-subreg-index instead;
    // the regalloc + virtreg-rewriter resolves this to the right
    // physreg operand later.
    Register PtrLo = MRI.createVirtualRegister(&W65816::Wide16RegClass);
    Register PtrHi = MRI.createVirtualRegister(&W65816::Wide16RegClass);
    if (PeelOff) {
      // Peeled path: pull base halves from the ADC chain's inputs.
      BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrLo)
          .addReg(PeelBaseLo);
      BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrHi)
          .addReg(PeelBaseHi);
    } else {
      BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrLo)
          .addReg(Ptr, (RegState)0, llvm::sub_lo);
      BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrHi)
          .addReg(Ptr, (RegState)0, llvm::sub_hi);
    }

    // Spill each half to a fresh slot, reload via LDAfi.  Same RA-
    // pinning rationale as the i16 LDAptr inserter.
    int FILo = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                    /*isSpillSlot=*/false);
    int FIHi = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                    /*isSpillSlot=*/false);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
        .addReg(PtrLo).addFrameIndex(FILo).addImm(0);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
        .addReg(PtrHi).addFrameIndex(FIHi).addImm(0);

    // Change 3: $E0/$E2 staging CSE.  Look backward in this MBB for
    // the previous ptr32-deref expansion.  If its base halves match
    // ours (same vreg source) and nothing between has clobbered
    // $E0/$E2/$Y or the staged values, skip the LDAfi+STA_DP pairs
    // and reuse the previously-staged $E0..$E2.
    //
    // Inserter pattern signature (from below, latest-emitted first):
    //   STA_DP $E2 (impl A)
    //   LDAfi <FIHi'> -> A
    //   STA_DP $E0 (impl A)
    //   LDAfi <FILo'> -> A
    //   STAfi <srcHi'>, FIHi', 0     <- prior PtrHi
    //   STAfi <srcLo'>, FILo', 0     <- prior PtrLo
    bool ReuseStaging = false;
    {
      Register MySrcLo = PeelOff ? PeelBaseLo : Ptr;
      Register MySrcHi = PeelOff ? PeelBaseHi : Register();
      // For non-peel path, both halves come from `Ptr` via subreg; the
      // CSE check uses the whole Ptr vreg (so two LDAptr32 with the
      // same Ptr vreg can share staging).
      auto It = MI.getIterator();
      MachineInstr *PrevStaE2 = nullptr;
      MachineInstr *PrevLdaHi = nullptr;
      MachineInstr *PrevStaE0 = nullptr;
      MachineInstr *PrevLdaLo = nullptr;
      MachineInstr *PrevStaHi = nullptr;
      MachineInstr *PrevStaLo = nullptr;
      auto clobbersE0E2 = [&](MachineInstr &PrevMI) -> bool {
        // Any call clobbers everything in DP — including $E0..$E3.
        if (PrevMI.isCall()) return true;
        switch (PrevMI.getOpcode()) {
        // FrameLowering's long-indirect expansion of these uses $E2
        // as A-stash scratch (see W65816RegisterInfo.cpp).
        case W65816::ADCfi: case W65816::ADCEfi:
        case W65816::ANDfi: case W65816::ORAfi: case W65816::EORfi:
        case W65816::SBCfi: case W65816::SBCEfi:
        case W65816::CMPfi:
          return true;
        case W65816::STA_DP:
        case W65816::STZ_DP:
          if (PrevMI.getOperand(0).isImm()) {
            int64_t Imm = PrevMI.getOperand(0).getImm();
            if (Imm == 0xE0 || Imm == 0xE1 ||
                Imm == 0xE2 || Imm == 0xE3)
              return true;
          }
          break;
        }
        return false;
      };
      // Scan back, fail-soft.
      const unsigned MaxScan = 60;
      unsigned Scanned = 0;
      while (It != BB->begin() && Scanned++ < MaxScan) {
        --It;
        MachineInstr &P = *It;
        if (!PrevStaE2) {
          if (P.getOpcode() == W65816::STA_DP &&
              P.getOperand(0).isImm() &&
              P.getOperand(0).getImm() == 0xE2) {
            PrevStaE2 = &P;
            continue;
          }
          if (clobbersE0E2(P)) break;
          continue;
        }
        // After PrevStaE2, expect LDAfi <FIHi'>.
        if (!PrevLdaHi) {
          if (P.getOpcode() == W65816::LDAfi) { PrevLdaHi = &P; continue; }
          break;
        }
        if (!PrevStaE0) {
          if (P.getOpcode() == W65816::STA_DP &&
              P.getOperand(0).isImm() &&
              P.getOperand(0).getImm() == 0xE0) {
            PrevStaE0 = &P;
            continue;
          }
          break;
        }
        if (!PrevLdaLo) {
          if (P.getOpcode() == W65816::LDAfi) { PrevLdaLo = &P; continue; }
          break;
        }
        // Now look for STAfi srcHi', FIHi' and STAfi srcLo', FILo'.
        // They appear in either order; the inserter above emits Lo first
        // then Hi, but scanning back, we hit Hi first.
        if (!PrevStaHi) {
          if (P.getOpcode() == W65816::STAfi &&
              P.getOperand(1).isFI() &&
              P.getOperand(1).getIndex() ==
                  PrevLdaHi->getOperand(1).getIndex()) {
            PrevStaHi = &P;
            continue;
          }
          break;
        }
        if (!PrevStaLo) {
          if (P.getOpcode() == W65816::STAfi &&
              P.getOperand(1).isFI() &&
              P.getOperand(1).getIndex() ==
                  PrevLdaLo->getOperand(1).getIndex()) {
            PrevStaLo = &P;
            // Done with the structural match — fall through to operand
            // comparison.
          }
          break;
        }
      }
      if (PrevStaLo && PrevStaHi) {
        Register PrevSrcLo = PrevStaLo->getOperand(0).getReg();
        Register PrevSrcHi = PrevStaHi->getOperand(0).getReg();
        // Match if the source vregs are identical to mine.  For non-peel
        // path, PtrLo/PtrHi were freshly created via COPY from Ptr.sub_*
        // — match by tracing PrevSrcLo/Hi back through their COPY (if
        // any) to the Ptr vreg.
        auto traceToPtr = [&](Register R) -> Register {
          if (!R.isVirtual()) return R;
          MachineInstr *D = MRI.getUniqueVRegDef(R);
          while (D && D->isCopy()) {
            const MachineOperand &S = D->getOperand(1);
            if (!S.isReg() || !S.getReg().isVirtual()) break;
            R = S.getReg();
            D = MRI.getUniqueVRegDef(R);
            // For subreg copies, stop — we'd lose sub-half info.
            if (D && D->getOpcode() == TargetOpcode::REG_SEQUENCE) break;
          }
          return R;
        };
        Register MyTraceLo = traceToPtr(PeelOff ? PeelBaseLo : PtrLo);
        Register MyTraceHi = traceToPtr(PeelOff ? PeelBaseHi : PtrHi);
        Register PrevTraceLo = traceToPtr(PrevSrcLo);
        Register PrevTraceHi = traceToPtr(PrevSrcHi);
        if (MyTraceLo == PrevTraceLo && MyTraceHi == PrevTraceHi &&
            MyTraceLo.isValid() && MyTraceHi.isValid()) {
          ReuseStaging = true;
        }
      }
      (void)MySrcLo; (void)MySrcHi;  // not used directly; trace covers
    }

    // Stage the 24-bit address at $E0..$E2 unless CSE allows reusing
    // the previous staging.
    // STA_DP's tablegen def has no implicit A Use, so without an
    // explicit kill marker between adjacent LDAfi-STA_DP-LDAfi-STA_DP
    // pairs the fast regalloc collapses two A-loads into one (the
    // first's value is overwritten before STA_DP can store it).  Add
    // implicit Use of A on the STA_DP to encode the dependency.  This
    // also helps post-RA passes track A liveness correctly.
    if (!ReuseStaging) {
      BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi),
              W65816::A).addFrameIndex(FILo).addImm(0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::STA_DP)).addImm(0xE0)
          .addReg(W65816::A, RegState::Implicit);
      BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi),
              W65816::A).addFrameIndex(FIHi).addImm(0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::STA_DP)).addImm(0xE2)
          .addReg(W65816::A, RegState::Implicit);
    }

    if (IsLoad) {
      Register Dst = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(PeelOff);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(ptrLoadOpcode(MI))).addImm(0xE0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), Dst).addReg(W65816::A);
    } else {
      Register Val = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), W65816::A).addReg(Val);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(PeelOff);
      // Byte store: one atomic STB_DPIndLongY pseudo (AsmPrinter expands
      // to SEP #$20 ; sta [dp],y ; REP #$20).  See STB_DPIndLongY in the
      // .td: emitting SEP/STA/REP as three MIs let the -O0 fast RA wedge
      // a 16-bit reload into the M=8 window, truncating a live value.
      if (IsByteStore)
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STB_DPIndLongY)).addImm(0xE0);
      else
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STA_DPIndLongY)).addImm(0xE0);
    }
    MI.eraseFromParent();
    if (DeadPtrDef) DeadPtrDef->eraseFromParent();
    if (DeadLoDef)  DeadLoDef->eraseFromParent();
    if (DeadHiDef)  DeadHiDef->eraseFromParent();
    for (MachineInstr *D : ExtraChainDeads) D->eraseFromParent();
    return BB;
  }
  case W65816::LDAptr32Off:
  case W65816::STAptr32Off:
  case W65816::STBptr32Off:
  case W65816::LDAptr32Idx:
  case W65816::STAptr32Idx:
  case W65816::STBptr32Idx: {
    // ptr32 deref with constant offset.  The 65816's `[dp],Y` adds Y
    // to the 24-bit pointer at `dp..dp+2` to form the effective
    // address — so we can stage the RAW pointer at $E0..$E2 and put
    // the offset in Y, skipping the i32-add carry chain entirely.
    //
    // Saves ~3 instructions per access vs the previous approach
    // (which did `lo+off; hi+carry` to compute the pointer then
    // derefed with Y=0).  Big win on heavy struct-field code like
    // Lua's lapi.c.  See memory: ptr32-deref-fold-layer1-mi-opcodes.
    //
    // Bank-wrap caveat: `[dp],Y` doesn't propagate Y into the bank
    // byte at $E2 — if pointer+Y crosses a bank boundary, the result
    // wraps within the 24-bit address space (not into the next bank).
    // For struct fields with offsets < 64KB on malloc'd or globally-
    // allocated objects that don't straddle bank boundaries this is
    // safe; the caller must not place objects spanning $XX:FFFF.
    //
    // Dead unless ptr32 mode is active.
    MachineFunction *MF = BB->getParent();
    const W65816Subtarget &STI = MF->getSubtarget<W65816Subtarget>();
    const W65816InstrInfo &TII = *STI.getInstrInfo();
    MachineRegisterInfo &MRI = MF->getRegInfo();
    DebugLoc DL = MI.getDebugLoc();
    bool IsLoad = MI.getOpcode() == W65816::LDAptr32Off ||
                  MI.getOpcode() == W65816::LDAptr32Idx;
    bool IsByteStore = MI.getOpcode() == W65816::STBptr32Off ||
                       MI.getOpcode() == W65816::STBptr32Idx;
    // The Idx forms carry a 16-bit index before the offset: Y = idx + off,
    // set before the staging below, which leaves Y alone.
    bool HasIdx = MI.getOpcode() == W65816::LDAptr32Idx ||
                  MI.getOpcode() == W65816::STAptr32Idx ||
                  MI.getOpcode() == W65816::STBptr32Idx;
    Register Ptr = MI.getOperand(1).getReg();
    int64_t Off = MI.getOperand(HasIdx ? 3 : 2).getImm();
    if (HasIdx) {
      Register YSrc = MI.getOperand(2).getReg();
      if (Off != 0) {
        Register T0 = MRI.createVirtualRegister(&W65816::Acc16RegClass);
        Register T1 = MRI.createVirtualRegister(&W65816::Acc16RegClass);
        BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), T0)
            .addReg(YSrc);
        BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::ADCi16imm), T1)
            .addReg(T0)
            .addImm(Off);
        YSrc = T1;
      }
      BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY),
              W65816::Y)
          .addReg(YSrc);
    }
    // See LDAptr32 inserter above: vreg sub-regs need COPY-with-subreg
    // (TRI.getSubReg is physreg-only at custom-inserter time).
    Register PtrLo = MRI.createVirtualRegister(&W65816::Wide16RegClass);
    Register PtrHi = MRI.createVirtualRegister(&W65816::Wide16RegClass);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrLo)
        .addReg(Ptr, (RegState)0, llvm::sub_lo);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY), PtrHi)
        .addReg(Ptr, (RegState)0, llvm::sub_hi);

    int FILo = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                    /*isSpillSlot=*/false);
    int FIHi = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                    /*isSpillSlot=*/false);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
        .addReg(PtrLo).addFrameIndex(FILo).addImm(0);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
        .addReg(PtrHi).addFrameIndex(FIHi).addImm(0);

    // Each STA_DP names its use of A, as in the LDAptr32 inserter: its
    // opcode has none, and the -O0 allocator, taking A to be free after
    // the LDAfi, put the stored value's reload between the two.
    // ptr_lo -> $E0..$E1 (no offset add)
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi),
            W65816::A).addFrameIndex(FILo).addImm(0);
    BuildMI(*BB, MI.getIterator(), DL,
            TII.get(W65816::STA_DP)).addImm(0xE0)
          .addReg(W65816::A, RegState::Implicit);

    // ptr_hi -> $E2..$E3 (no carry propagation needed)
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi),
            W65816::A).addFrameIndex(FIHi).addImm(0);
    BuildMI(*BB, MI.getIterator(), DL,
            TII.get(W65816::STA_DP)).addImm(0xE2)
          .addReg(W65816::A, RegState::Implicit);

    if (IsLoad) {
      Register Dst = MI.getOperand(0).getReg();
      if (!HasIdx)
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::LDY_Imm16)).addImm(Off);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(ptrLoadOpcode(MI))).addImm(0xE0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), Dst).addReg(W65816::A);
    } else {
      Register Val = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), W65816::A).addReg(Val);
      if (!HasIdx)
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::LDY_Imm16)).addImm(Off);
      // Byte store: one atomic STB_DPIndLongY pseudo (AsmPrinter expands
      // to SEP #$20 ; sta [dp],y ; REP #$20).  See STB_DPIndLongY in the
      // .td: emitting SEP/STA/REP as three MIs let the -O0 fast RA wedge
      // a 16-bit reload into the M=8 window, truncating a live value.
      if (IsByteStore)
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STB_DPIndLongY)).addImm(0xE0);
      else
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STA_DPIndLongY)).addImm(0xE0);
    }
    MI.eraseFromParent();
    return BB;
  }
  case W65816::LDAptrOff:
  case W65816::STAptrOff:
  case W65816::STBptrOff: {
    // Pointer access with a constant offset.  Folds the offset into
    // the pointer (CLC; ADC #off in A) BEFORE staging at $E0..$E2,
    // then accesses via [$E0],Y with Y=0.  We can't fold into Y
    // because [dp],Y on the W65816 adds Y to the full 24-bit pointer
    // — for a negative Y like 0xFFFE (= -2 signed), the addition
    // crosses into bank 1.  Folding into the pointer keeps the add
    // at 16-bit (in A) so the bank byte stays 0.
    //
    // DBR-independent — see LDAptr/STAptr/STBptr.
    MachineFunction *MF = BB->getParent();
    const W65816Subtarget &STI = MF->getSubtarget<W65816Subtarget>();
    const W65816InstrInfo &TII = *STI.getInstrInfo();
    DebugLoc DL = MI.getDebugLoc();
    bool IsLoad = MI.getOpcode() == W65816::LDAptrOff;
    bool IsByteStore = MI.getOpcode() == W65816::STBptrOff;
    Register Ptr = MI.getOperand(1).getReg();
    int64_t Off = MI.getOperand(2).getImm();

    // Spill the pointer vreg to a fresh 2-byte stack slot, then
    // reload via LDAfi.  Forces RA to materialize the source — see
    // the LDAptr/STAptr/STBptr case below for the full rationale.
    int FI = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                  /*isSpillSlot=*/false);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
        .addReg(Ptr).addFrameIndex(FI).addImm(0);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi),
            W65816::A).addFrameIndex(FI).addImm(0);

    // Compute ptr + off in A.  CLC + ADC for the add.
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::CLC));
    BuildMI(*BB, MI.getIterator(), DL,
            TII.get(W65816::ADC_Imm16)).addImm(Off)
          .addReg(W65816::A, RegState::Implicit)
          .addReg(W65816::A, RegState::ImplicitDefine);
    BuildMI(*BB, MI.getIterator(), DL,
            TII.get(W65816::STA_DP)).addImm(0xE0)
          .addReg(W65816::A, RegState::Implicit);
    if (LoaderBankDeref) {
      // Bank byte from $BE (crt0-initialised) — Loader compat path.
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDA_DP)).addImm(0xBE)
          .addReg(W65816::A, RegState::ImplicitDefine);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::STA_DP)).addImm(0xE2)
          .addReg(W65816::A, RegState::Implicit);
    } else {
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::STZ_DP)).addImm(0xE2);
    }

    if (IsLoad) {
      Register Dst = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(ptrLoadOpcode(MI))).addImm(0xE0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), Dst).addReg(W65816::A);
    } else {
      Register Val = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), W65816::A).addReg(Val);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(0);
      // Byte store: one atomic STB_DPIndLongY pseudo (AsmPrinter expands
      // to SEP #$20 ; sta [dp],y ; REP #$20).  See STB_DPIndLongY in the
      // .td: emitting SEP/STA/REP as three MIs let the -O0 fast RA wedge
      // a 16-bit reload into the M=8 window, truncating a live value.
      if (IsByteStore)
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STB_DPIndLongY)).addImm(0xE0);
      else
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STA_DPIndLongY)).addImm(0xE0);
    }
    MI.eraseFromParent();
    return BB;
  }
  case W65816::LDAptr:
  case W65816::LDAptrBank0:
  case W65816::STAptr:
  case W65816::STBptr: {
    // Pointer load/store via [dp],Y indirect-long (opcodes 0xB7 / 0x97):
    //   STA $E0           ; pointer low/hi at $E0..$E1
    //   STZ $E2           ; bank byte at $E2 = 0
    //   LDY #0
    //   LDA [$E0], Y      ; bank 0:ptr + 0
    //   STA [$E0], Y
    // Bank-explicit ZERO — DBR-independent.  Both the runInMame stack
    // ($00:0FFF down) and BSS / heap globals (placed at $00:xxxx) live
    // in bank 0, so pointer-derefs always reach the right memory even
    // when the user has switched DBR for a bank-2 store via `pha;plb`.
    //
    // Trade-off: under GS/OS Loader the user's data lives in their bank
    // (not bank 0), so library functions that write directly to globals
    // via `sta abs` (DBR-relative, lands in user bank) and user code that
    // reads via pointer-deref (lands in bank 0 by this lowering) get
    // INCONSISTENT results — silent miscompile.  gmtime hit this with
    // its __gmtimeBuf static.  Workaround for affected library code:
    // launder the buffer pointer through inline asm (see gmtime in
    // runtime/src/timeExt.c) so clang doesn't IPSCCP-fold it; the writes
    // then go via [dp],Y too and match the user reads.
    //
    // Const-int pointers (`*(volatile uint16 *)0x5000 = v`) are NOT
    // lowered through this pseudo — TableGen patterns route them to
    // STAlong / STA8long / STAabs by type.  See InstrInfo.td.
    //
    // We use $E0..$E2 in libcall-scratch DP — safe because the
    // pseudo expansion is a leaf (no calls between SEP and STA),
    // and any subsequent libcall reinitialises its own scratch.
    //
    // Why [dp],Y not abs-long-X (`STA $0,X`)?  abs-long-X is shorter
    // (~3 bytes less) but uses X to hold the pointer.  In high-
    // pressure functions like the recursive expression parser, X
    // is often live with another value, and forcing X to be free
    // for every pointer-deref triggered "ran out of registers".
    // [dp],Y uses A and Y only — leaves X for spill-bridge use.
    //
    // STBptr (truncating i8 store) wraps the actual STA in SEP/REP
    // so M=8 across the store and only one byte is written.
    MachineFunction *MF = BB->getParent();
    const W65816Subtarget &STI = MF->getSubtarget<W65816Subtarget>();
    const W65816InstrInfo &TII = *STI.getInstrInfo();
    DebugLoc DL = MI.getDebugLoc();
    bool IsLoad = MI.getOpcode() == W65816::LDAptr ||
                  MI.getOpcode() == W65816::LDAptrBank0;
    bool IsByteStore = MI.getOpcode() == W65816::STBptr;
    // LDAptrBank0 hardcodes bank=0 (STZ $E2) regardless of LoaderBankDeref.
    // Used by va_arg under Loader where the deref is a stack pointer
    // (= bank 0 always on W65816) but $BE points to our code bank.
    bool ForceBank0 = MI.getOpcode() == W65816::LDAptrBank0;

    Register Ptr = MI.getOperand(1).getReg();

    // PROVENANCE FIX: a deref of a MATERIALISED GLOBAL ADDRESS is exactly a
    // DBR-relative absolute access to that global -- the same thing a direct
    // `global` reference compiles to (LDAabs / STAabs).  Detect it (the pointer
    // traces, through COPYs, to an LDAi16imm of a global/external symbol) and
    // emit the abs form, skipping the [dp],Y pointer deref entirely.  The deref
    // path forces the bank byte to 0 (STZ $E2), which is correct for a stack
    // pointer (the 65816 stack is always bank 0) but WRONG for a global: under
    // the GS/OS Loader a global lives in DBR's bank, not bank 0, and abs is
    // DBR-relative so it lands in the right bank.  Without this, a global whose
    // address gets spilled/reloaded under register pressure (losing its Wrapper
    // node, so it selects LDAptr instead of LDAabs) reads bank-0 garbage --
    // observed live as RetroNet's gX.id read via a spilled global pointer
    // returning 0xAD, so its FILE_REQUEST carried a junk transfer id.  Note we
    // canNOT just source the bank from $BE: $BE is the code segment's PBR, and
    // in a multi-segment program the data (BSS) segment is a DIFFERENT bank, so
    // only DBR (via abs) is correct.  Only globals take this path; stack/heap
    // pointers keep the deref.  va_arg (ForceBank0) is a stack pointer, never a
    // global, but gate on it anyway for clarity.
    if (!ForceBank0) {
      MachineRegisterInfo &MRI = MF->getRegInfo();
      const MachineOperand *GlobalMO = nullptr;
      Register P = Ptr;
      for (int hops = 0; hops < 4 && P.isVirtual(); ++hops) {
        MachineInstr *Def = MRI.getVRegDef(P);
        if (!Def)
          break;
        unsigned DOp = Def->getOpcode();
        if (DOp == W65816::LDAi16imm && Def->getNumOperands() >= 2 &&
            (Def->getOperand(1).isGlobal() || Def->getOperand(1).isSymbol())) {
          GlobalMO = &Def->getOperand(1);
          break;
        }
        if (DOp == TargetOpcode::COPY && Def->getOperand(1).isReg() &&
            Def->getOperand(1).getReg().isVirtual()) {
          P = Def->getOperand(1).getReg();
          continue;
        }
        break;
      }
      if (GlobalMO) {
        MachineOperand G = *GlobalMO;
        if (IsLoad) {
          Register Dst = MI.getOperand(0).getReg();
          BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAabs), Dst)
              .add(G);
        } else if (IsByteStore) {
          Register Val = MI.getOperand(0).getReg();
          BuildMI(*BB, MI.getIterator(), DL, TII.get(TargetOpcode::COPY),
                  W65816::A).addReg(Val);
          BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STA8abs))
              .addReg(W65816::A).add(G);
        } else {
          Register Val = MI.getOperand(0).getReg();
          BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAabs))
              .addReg(Val).add(G);
        }
        MI.eraseFromParent();
        return BB;
      }
    }

    // Why we spill the pointer to a fresh stack slot first:
    // a direct `COPY $a = ptr_vreg ; STA $E0` lets RA elide the COPY
    // when ptr_vreg is already allocated to A.  In a loop body where
    // multiple Acc16 PHIs (pointer + accumulator) compete for A, the
    // PHI elimination pass picks one to be in A at the bottom of the
    // block and silently drops the COPY needed to refresh A with the
    // OTHER value at the top of the next iteration — silent miscompile
    // (sumTable read its own accumulator as the pointer on iter 2+).
    // STAfi forces RA to materialize ptr_vreg's value so it gets stored
    // to the slot, then LDAfi reads it back as a real machine load.
    int FI = MF->getFrameInfo().CreateStackObject(2, Align(2),
                                                  /*isSpillSlot=*/false);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::STAfi))
        .addReg(Ptr).addFrameIndex(FI).addImm(0);
    BuildMI(*BB, MI.getIterator(), DL, TII.get(W65816::LDAfi),
            W65816::A).addFrameIndex(FI).addImm(0);

    BuildMI(*BB, MI.getIterator(), DL,
            TII.get(W65816::STA_DP)).addImm(0xE0)
          .addReg(W65816::A, RegState::Implicit);
    if (LoaderBankDeref && !ForceBank0) {
      // Bank byte from $BE (crt0-initialised) — Loader compat path.
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDA_DP)).addImm(0xBE)
          .addReg(W65816::A, RegState::ImplicitDefine);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::STA_DP)).addImm(0xE2)
          .addReg(W65816::A, RegState::Implicit);
    } else {
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::STZ_DP)).addImm(0xE2);
    }

    if (IsLoad) {
      Register Dst = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(ptrLoadOpcode(MI))).addImm(0xE0);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), Dst).addReg(W65816::A);
    } else {
      Register Val = MI.getOperand(0).getReg();
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(TargetOpcode::COPY), W65816::A).addReg(Val);
      BuildMI(*BB, MI.getIterator(), DL,
              TII.get(W65816::LDY_Imm16)).addImm(0);
      // Byte store: one atomic STB_DPIndLongY pseudo (AsmPrinter expands
      // to SEP #$20 ; sta [dp],y ; REP #$20).  See STB_DPIndLongY in the
      // .td: emitting SEP/STA/REP as three MIs let the -O0 fast RA wedge
      // a 16-bit reload into the M=8 window, truncating a live value.
      if (IsByteStore)
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STB_DPIndLongY)).addImm(0xE0);
      else
        BuildMI(*BB, MI.getIterator(), DL,
                TII.get(W65816::STA_DPIndLongY)).addImm(0xE0);
    }
    MI.eraseFromParent();
    return BB;
  }
  case W65816::SELECT_CC8:
  case W65816::SELECT_CC16: {
    const W65816Subtarget &STI = BB->getParent()->getSubtarget<W65816Subtarget>();
    const W65816InstrInfo &TII = *STI.getInstrInfo();
    MachineRegisterInfo &MRI = BB->getParent()->getRegInfo();
    DebugLoc DL = MI.getDebugLoc();
    MachineFunction *MF = BB->getParent();
    const BasicBlock *LLVM_BB = BB->getBasicBlock();
    MachineFunction::iterator It = ++BB->getIterator();

    MachineBasicBlock *thisMBB  = BB;
    MachineBasicBlock *copy0MBB = MF->CreateMachineBasicBlock(LLVM_BB);
    MachineBasicBlock *sinkMBB  = MF->CreateMachineBasicBlock(LLVM_BB);
    MF->insert(It, copy0MBB);
    MF->insert(It, sinkMBB);

    // Move the rest of thisMBB after MI to sinkMBB.
    sinkMBB->splice(sinkMBB->begin(), BB,
                    std::next(MachineBasicBlock::iterator(MI)), BB->end());
    sinkMBB->transferSuccessorsAndUpdatePHIs(BB);

    unsigned CC = MI.getOperand(3).getImm();

    // Helper: if `OpReg` is defined by a single-use, side-effect-free,
    // constant-source LDA in thisMBB, MOVE that LDA into `DstMBB` (at
    // its start).  Returns true on success.
    auto tryHoistConstInit = [&](Register OpReg,
                                 MachineBasicBlock *DstMBB) -> bool {
      if (!OpReg.isVirtual()) return false;
      if (!MRI.hasOneNonDBGUse(OpReg)) return false;
      MachineInstr *Def = MRI.getUniqueVRegDef(OpReg);
      if (!Def || Def->getParent() != thisMBB) return false;
      if (Def->getOpcode() != W65816::LDAi16imm &&
          Def->getOpcode() != W65816::LDAi8imm)
        return false;
      if (Def->getNumOperands() < 2 || !Def->getOperand(1).isImm())
        return false;
      Def->removeFromParent();
      DstMBB->insert(DstMBB->begin(), Def);
      return true;
    };

    Register TValReg = MI.getOperand(1).getReg();
    Register FValReg = MI.getOperand(2).getReg();
    auto IsConstLda = [&](Register R) {
      if (!R.isVirtual() || !MRI.hasOneNonDBGUse(R)) return false;
      MachineInstr *D = MRI.getUniqueVRegDef(R);
      return D && D->getParent() == thisMBB &&
             (D->getOpcode() == W65816::LDAi16imm ||
              D->getOpcode() == W65816::LDAi8imm) &&
             D->getNumOperands() >= 2 && D->getOperand(1).isImm();
    };

    bool BothConst = (CC < W65816CC::COND_GT_MB) &&
                     IsConstLda(TValReg) && IsConstLda(FValReg);

    if (BothConst) {
      // 4-block diamond: thisMBB has only the test (CMP) and Bxx; the
      // tval and fval LDAs each live in their own destination block,
      // which is reached only via the branch — so neither LDA's flag
      // side-effect can corrupt the CMP→Bxx test window.  This is the
      // proper fix for the "LDA between CMP and Bxx" bug catalogued in
      // project_known_issue_lda_flags.md (replacing the earlier 3-block
      // workaround that only hoisted fval).
      //
      //   thisMBB:  ...; CMP; Bxx tvalMBB
      //   copy0MBB: LDA #fval; BRA sinkMBB    (FALSE path)
      //   tvalMBB:  LDA #tval                (TRUE path; falls to sink)
      //   sinkMBB:  PHI [tval from tvalMBB, fval from copy0MBB]
      MachineBasicBlock *tvalMBB = MF->CreateMachineBasicBlock(LLVM_BB);
      MF->insert(sinkMBB->getIterator(), tvalMBB);
      BB->addSuccessor(copy0MBB);
      BB->addSuccessor(tvalMBB);
      copy0MBB->addSuccessor(sinkMBB);
      tvalMBB->addSuccessor(sinkMBB);
      unsigned BrOp = getBranchOpcodeForCC(CC);
      BuildMI(thisMBB, DL, TII.get(BrOp)).addMBB(tvalMBB);
      BuildMI(copy0MBB, DL, TII.get(W65816::BRA)).addMBB(sinkMBB);
      tryHoistConstInit(TValReg, tvalMBB);
      tryHoistConstInit(FValReg, copy0MBB);
      BuildMI(*sinkMBB, sinkMBB->begin(), DL, TII.get(W65816::PHI),
              MI.getOperand(0).getReg())
          .addReg(TValReg).addMBB(tvalMBB)
          .addReg(FValReg).addMBB(copy0MBB);
    } else {
      // 3-block diamond: keep the existing layout and (where possible)
      // hoist fval into copy0MBB.  Used when one or both operands are
      // computed values (not constants), or when the multi-branch CC
      // requires two Bxx in thisMBB.
      BB->addSuccessor(copy0MBB);
      BB->addSuccessor(sinkMBB);
      if (CC < W65816CC::COND_GT_MB) {
        unsigned BrOp = getBranchOpcodeForCC(CC);
        BuildMI(thisMBB, DL, TII.get(BrOp)).addMBB(sinkMBB);
      } else {
        MultiBranch MB = getMultiBranch(CC);
        MachineBasicBlock *Tgt1 = MB.FirstToTrue  ? sinkMBB : copy0MBB;
        MachineBasicBlock *Tgt2 = MB.SecondToTrue ? sinkMBB : copy0MBB;
        BuildMI(thisMBB, DL, TII.get(MB.First)).addMBB(Tgt1);
        BuildMI(thisMBB, DL, TII.get(MB.Second)).addMBB(Tgt2);
      }
      copy0MBB->addSuccessor(sinkMBB);
      tryHoistConstInit(FValReg, copy0MBB);
      BuildMI(*sinkMBB, sinkMBB->begin(), DL, TII.get(W65816::PHI),
              MI.getOperand(0).getReg())
          .addReg(TValReg).addMBB(thisMBB)
          .addReg(FValReg).addMBB(copy0MBB);
    }

    MI.eraseFromParent();
    return sinkMBB;
  }
  }
}


void W65816TargetLowering::computeKnownBitsForFrameIndex(int FIOp,
                                                         KnownBits &Known,
                                                         const MachineFunction &MF) const {
  // See the header: stack objects carry no realised alignment here, so
  // nothing about the address is known.
  (void)FIOp;
  (void)MF;
  (void)Known;
}
