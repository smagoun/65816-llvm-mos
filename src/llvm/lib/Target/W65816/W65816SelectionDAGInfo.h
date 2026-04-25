//===-- W65816SelectionDAGInfo.h - W65816 SelectionDAG Info -----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_W65816_W65816SELECTIONDAGINFO_H
#define LLVM_LIB_TARGET_W65816_W65816SELECTIONDAGINFO_H

#include "llvm/CodeGen/SelectionDAGTargetInfo.h"

#define GET_SDNODE_ENUM
#include "W65816GenSDNodeInfo.inc"

namespace llvm {

class W65816SelectionDAGInfo : public SelectionDAGGenTargetInfo {
public:
  W65816SelectionDAGInfo();
  ~W65816SelectionDAGInfo() override;
};

} // namespace llvm

#endif
