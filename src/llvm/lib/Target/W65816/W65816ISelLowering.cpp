//===-- W65816ISelLowering.cpp - W65816 DAG Lowering Implementation -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Minimum DAG lowering sufficient for a no-argument function returning an
// i16 constant.  Argument passing and non-trivial calls still unimplemented.
//
//===----------------------------------------------------------------------===//

#include "W65816ISelLowering.h"
#include "W65816SelectionDAGInfo.h"
#include "W65816Subtarget.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

#define DEBUG_TYPE "w65816-lower"

W65816TargetLowering::W65816TargetLowering(const TargetMachine &TM,
                                           const W65816Subtarget &STI)
    : TargetLowering(TM, STI) {
  // Register classes for the two scalar modes.  The register allocator sees
  // A, X and Y as both 8-bit and 16-bit; a later REP/SEP pass is responsible
  // for ensuring the dynamic mode matches the selected class.
  addRegisterClass(MVT::i8,  &W65816::Acc8RegClass);
  addRegisterClass(MVT::i16, &W65816::Acc16RegClass);

  computeRegisterProperties(STI.getRegisterInfo());

  setStackPointerRegisterToSaveRestore(W65816::SP);
  setBooleanContents(ZeroOrOneBooleanContent);
  setBooleanVectorContents(ZeroOrOneBooleanContent);

  // GlobalAddress and ExternalSymbol: lower to W65816ISD::Wrapper so a
  // tablegen pattern can fold them into instruction operands.
  setOperationAction(ISD::GlobalAddress,  MVT::i16, Custom);
  setOperationAction(ISD::ExternalSymbol, MVT::i16, Custom);

  // BR_CC is custom-lowered to a CMP + W65816ISD::BR_CC chain so we can
  // emit the right BEQ/BNE/BCS/BCC mnemonic per condition.
  setOperationAction(ISD::BR_CC,    MVT::i16, Custom);
  setOperationAction(ISD::BR_CC,    MVT::i8,  Custom);
  setOperationAction(ISD::BRCOND,   MVT::Other, Expand);
  setOperationAction(ISD::BR_JT,    MVT::Other, Expand);

  // SELECT / SELECT_CC: leave as default for now.  Expanding either
  // currently infinite-loops because they cross-expand into each other
  // without a base case.  Custom lowering to a Bxx + branch + phi
  // pattern is the right fix; tracked separately.

  // The 65816 has no hardware multiplier or divider.  Multiply by a
  // power-of-two constant is auto-rewritten to shifts by the DAG
  // combiner; arbitrary multiply / divide / mod fail to select today.
  // Real support needs (a) library functions (`__mulhi3` etc.) and
  // (b) multi-arg call lowering — both are tracked separately.
  setOperationAction(ISD::MULHU,  MVT::i16, Expand);
  setOperationAction(ISD::MULHS,  MVT::i16, Expand);
  setOperationAction(ISD::SMUL_LOHI, MVT::i16, Expand);
  setOperationAction(ISD::UMUL_LOHI, MVT::i16, Expand);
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

SDValue W65816TargetLowering::LowerBR_CC(SDValue Op, SelectionDAG &DAG) const {
  SDValue Chain  = Op.getOperand(0);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(1))->get();
  SDValue LHS    = Op.getOperand(2);
  SDValue RHS    = Op.getOperand(3);
  SDValue Dest   = Op.getOperand(4);
  SDLoc DL(Op);

  // CMP wants the comparand (constant or memory) on the right.  If a DAG
  // pre-pass put the constant on the left, swap and flip the condition.
  if (isa<ConstantSDNode>(LHS) && !isa<ConstantSDNode>(RHS)) {
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
  }

  // Rewrite SETULE / SETUGT / SETLE / SETGT to SETULT / SETUGE / SETLT /
  // SETGE with constant +/- 1.  This keeps the variable on the LHS (so
  // our pattern matches) and lets us use the BCS / BCC / BMI / BPL
  // mnemonics natively.  Only valid when the constant is not at its
  // signed/unsigned boundary; for now we just bail in that pathological
  // case.
  if (auto *RhsConst = dyn_cast<ConstantSDNode>(RHS)) {
    int64_t V = RhsConst->getSExtValue();
    if (CC == ISD::SETULE && (uint64_t)V < 0xffff) {
      RHS = DAG.getConstant(V + 1, DL, RHS.getValueType());
      CC = ISD::SETULT;
    } else if (CC == ISD::SETUGT && (uint64_t)V < 0xffff) {
      RHS = DAG.getConstant(V + 1, DL, RHS.getValueType());
      CC = ISD::SETUGE;
    } else if (CC == ISD::SETLE && V < 0x7fff) {
      RHS = DAG.getConstant(V + 1, DL, RHS.getValueType());
      CC = ISD::SETLT;
    } else if (CC == ISD::SETGT && V < 0x7fff) {
      RHS = DAG.getConstant(V + 1, DL, RHS.getValueType());
      CC = ISD::SETGE;
    }
  }

  // Final fallback: any condition we didn't handle yet might still be
  // representable by swapping operands (e.g. SETUGT b a → SETULT a b).
  // Try once if the direct map doesn't recognise it.
  W65816CC::CondCode TCC = mapCC(CC);
  if (TCC == W65816CC::COND_INVALID) {
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
    TCC = mapCC(CC);
  }
  if (TCC == W65816CC::COND_INVALID)
    report_fatal_error("W65816: branch condition not yet implemented");

  SDValue Glue = DAG.getNode(W65816ISD::CMP, DL, MVT::Glue, LHS, RHS);
  SDValue CCOp = DAG.getTargetConstant(TCC, DL, MVT::i8);
  return DAG.getNode(W65816ISD::BR_CC, DL, MVT::Other, Chain, Dest, CCOp,
                     Glue);
}

SDValue W65816TargetLowering::LowerOperation(SDValue Op,
                                             SelectionDAG &DAG) const {
  switch (Op.getOpcode()) {
  case ISD::GlobalAddress:  return LowerGlobalAddress(Op, DAG);
  case ISD::ExternalSymbol: return LowerExternalSymbol(Op, DAG);
  case ISD::BR_CC:          return LowerBR_CC(Op, DAG);
  default:
    llvm_unreachable("W65816: unexpected operation in LowerOperation");
  }
}

SDValue W65816TargetLowering::LowerGlobalAddress(SDValue Op,
                                                 SelectionDAG &DAG) const {
  auto *GA = cast<GlobalAddressSDNode>(Op);
  SDLoc DL(Op);
  SDValue Tgt = DAG.getTargetGlobalAddress(GA->getGlobal(), DL, MVT::i16,
                                           GA->getOffset());
  return DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, Tgt);
}

SDValue W65816TargetLowering::LowerExternalSymbol(SDValue Op,
                                                  SelectionDAG &DAG) const {
  auto *ES = cast<ExternalSymbolSDNode>(Op);
  SDLoc DL(Op);
  SDValue Tgt = DAG.getTargetExternalSymbol(ES->getSymbol(), MVT::i16);
  return DAG.getNode(W65816ISD::Wrapper, DL, MVT::i16, Tgt);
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
  if (IsVarArg)
    report_fatal_error("W65816: vararg functions not yet supported");

  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  MachineRegisterInfo &MRI = MF.getRegInfo();

  unsigned ArgIdx = 0;
  // Stack offset is measured from S+1 (the WDC convention) and grows
  // upward as we walk through the stack-passed args.
  unsigned StackOffset = 4; // Skip 3 ret-addr bytes; first slot at S+4.
  for (const ISD::InputArg &Arg : Ins) {
    MVT VT = Arg.VT;
    if (VT != MVT::i16 && VT != MVT::i8)
      report_fatal_error("W65816: argument type not yet supported");

    if (ArgIdx == 0) {
      // First arg in A.
      Register VReg = MRI.createVirtualRegister(
          VT == MVT::i16 ? &W65816::Acc16RegClass : &W65816::Acc8RegClass);
      MRI.addLiveIn(W65816::A, VReg);
      InVals.push_back(DAG.getCopyFromReg(Chain, DL, VReg, VT));
    } else {
      // Subsequent args are loaded from the stack.  Use a fixed frame
      // object positioned at the absolute stack offset; the
      // eliminateFrameIndex pass turns it into LDA d,S.
      unsigned ObjSize = (VT == MVT::i16) ? 2 : 1;
      int FI = MFI.CreateFixedObject(ObjSize, StackOffset, /*Immutable*/true);
      StackOffset += ObjSize;
      SDValue FIN = DAG.getFrameIndex(FI, MVT::i16);
      InVals.push_back(DAG.getLoad(
          VT, DL, Chain, FIN,
          MachinePointerInfo::getFixedStack(MF, FI)));
    }
    ++ArgIdx;
  }
  return Chain;
}

SDValue
W65816TargetLowering::LowerCall(TargetLowering::CallLoweringInfo &CLI,
                                SmallVectorImpl<SDValue> &InVals) const {
  // Single-arg version: arg 0 in A; LowerFormalArguments accepts
  // additional args via the stack, but this side doesn't yet emit the
  // pushes.  Multi-arg call lowering wants a PUSHA pseudo with proper
  // SP unwinding via TSC/ADC #N/TCS in the ADJCALLSTACKUP pseudo —
  // tracked separately.
  SelectionDAG &DAG = CLI.DAG;
  SDLoc &DL = CLI.DL;
  SDValue Chain = CLI.Chain;
  SDValue Callee = CLI.Callee;
  auto &Outs = CLI.Outs;
  auto &OutVals = CLI.OutVals;
  auto &Ins = CLI.Ins;

  if (CLI.IsTailCall)
    CLI.IsTailCall = false;
  if (Outs.size() > 1)
    report_fatal_error("W65816: multi-argument calls not yet supported");
  if (Ins.size() > 1)
    report_fatal_error("W65816: multi-return calls not yet supported");

  Chain = DAG.getCALLSEQ_START(Chain, 0, 0, DL);

  SDValue Glue;
  if (!OutVals.empty()) {
    MVT VT = Outs[0].VT;
    Chain = DAG.getCopyToReg(Chain, DL, W65816::A, OutVals[0], Glue);
    Glue = Chain.getValue(1);
  }

  if (auto *GA = dyn_cast<GlobalAddressSDNode>(Callee))
    Callee = DAG.getTargetGlobalAddress(GA->getGlobal(), DL, MVT::i16);
  else if (auto *ES = dyn_cast<ExternalSymbolSDNode>(Callee))
    Callee = DAG.getTargetExternalSymbol(ES->getSymbol(), MVT::i16);

  SmallVector<SDValue, 4> CallOps = {Chain, Callee};
  if (!OutVals.empty())
    CallOps.push_back(DAG.getRegister(W65816::A, Outs[0].VT));
  if (Glue.getNode())
    CallOps.push_back(Glue);

  Chain = DAG.getNode(W65816ISD::CALL, DL,
                      DAG.getVTList(MVT::Other, MVT::Glue), CallOps);
  Glue = Chain.getValue(1);

  Chain = DAG.getCALLSEQ_END(Chain, 0, 0, Glue, DL);
  Glue = Chain.getValue(1);

  for (const ISD::InputArg &Arg : Ins) {
    MVT VT = Arg.VT;
    if (VT != MVT::i16 && VT != MVT::i8)
      report_fatal_error("W65816: return type not yet supported");
    SDValue V = DAG.getCopyFromReg(Chain, DL, W65816::A, VT, Glue);
    Chain = V.getValue(1);
    Glue = V.getValue(2);
    InVals.push_back(V);
  }

  return Chain;
}

SDValue W65816TargetLowering::LowerReturn(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs,
    const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
    SelectionDAG &DAG) const {
  // Copy scalar return values into A and emit a retglue chain.  Supports
  // one i16 return today; i8 would use the same A register in 8-bit mode,
  // and larger returns (i32 A:X, structures via hidden pointer) are future
  // work.
  // Copy each scalar return value into A and reference A in the RET_GLUE
  // operand list so the register allocator keeps the defining instructions
  // alive (otherwise dead-MI elimination strips them — the physreg copy
  // alone is not enough of a liveness signal).
  SDValue Glue;
  SmallVector<SDValue, 4> RetOps(1, Chain);
  for (unsigned i = 0, e = Outs.size(); i != e; ++i) {
    MVT VT = Outs[i].VT;
    if (VT != MVT::i16 && VT != MVT::i8)
      report_fatal_error("W65816: return type not yet supported");
    Chain = DAG.getCopyToReg(Chain, DL, W65816::A, OutVals[i], Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(W65816::A, VT));
  }

  RetOps[0] = Chain;
  if (Glue.getNode())
    RetOps.push_back(Glue);

  return DAG.getNode(W65816ISD::RET_GLUE, DL, MVT::Other, RetOps);
}
