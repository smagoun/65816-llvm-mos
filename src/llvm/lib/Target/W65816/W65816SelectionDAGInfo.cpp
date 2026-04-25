//===-- W65816SelectionDAGInfo.cpp - W65816 SelectionDAG Info -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "W65816SelectionDAGInfo.h"

#define GET_SDNODE_DESC
#include "W65816GenSDNodeInfo.inc"

using namespace llvm;

W65816SelectionDAGInfo::W65816SelectionDAGInfo()
    : SelectionDAGGenTargetInfo(W65816GenSDNodeInfo) {}

W65816SelectionDAGInfo::~W65816SelectionDAGInfo() = default;
