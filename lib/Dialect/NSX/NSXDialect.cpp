// SPDX-License-Identifier: Apache-2.0
#include "nsx/Dialect/NSX/NSXDialect.h"
#include "nsx/Dialect/NSX/NSXOps.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Casting.h"       // IWYU pragma: keep
#include "llvm/Support/LogicalResult.h" // IWYU pragma: keep
#include "mlir/IR/Builders.h" // IWYU pragma: keep
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/Types.h"
#include "mlir/IR/Value.h"
#include "mlir/Support/LLVM.h"

#include <cstdint>
#include <cstdlib>

using namespace mlir;
using namespace nsx;

#include "nsx/Dialect/NSX/NSXDialect.cpp.inc" // IWYU pragma: keep

void NSXDialect::initialize() {
  addOperations<
#define GET_OP_LIST
#include "nsx/Dialect/NSX/NSX.cpp.inc" // IWYU pragma: keep
      >();
}

static unsigned getBitWidth(Type ty) {
  return cast<IntegerType>(ty).getWidth();
}

LogicalResult ResizeOp::verify() {
  if (getBitWidth(getInput().getType()) == 0 ||
      getBitWidth(getResult().getType()) == 0)
    return emitOpError("bitwidth must be positive");
  return success();
}

LogicalResult SliceOp::verify() {
  int64_t inW = getBitWidth(getInput().getType());
  int64_t outW = getBitWidth(getResult().getType());
  int32_t msb = getMsbIdx();
  int32_t lsb = getLsbIdx();
  if (msb < 0 || lsb < 0 || msb >= inW || lsb >= inW)
    return emitOpError("slice indices out of bounds for input width ") << inW;
  int64_t expectedW = std::abs(static_cast<int64_t>(msb) -
                               static_cast<int64_t>(lsb)) +
                      1;
  if (outW != expectedW)
    return emitOpError("expected result width ")
           << expectedW << ", got " << outW;
  return success();
}

LogicalResult ConcatOp::verify() {
  if (getInputs().empty())
    return emitOpError("concat requires at least one operand");
  unsigned sum = 0;
  for (Value v : getInputs()) {
    unsigned w = getBitWidth(v.getType());
    if (w == 0)
      return emitOpError("concat operand bitwidth must be positive");
    sum += w;
  }
  unsigned outW = getBitWidth(getResult().getType());
  if (sum != outW)
    return emitOpError("concat result width ")
           << outW << " does not match sum of operand widths " << sum;
  return success();
}

static LogicalResult verifyPositiveWidthOp(Operation *op, Type ty) {
  if (getBitWidth(ty) == 0)
    return op->emitOpError("bitwidth must be positive");
  return success();
}

LogicalResult AddOp::verify() { return verifyPositiveWidthOp(*this, getType()); }
LogicalResult SubOp::verify() { return verifyPositiveWidthOp(*this, getType()); }
LogicalResult MulOp::verify() { return verifyPositiveWidthOp(*this, getType()); }
LogicalResult AndOp::verify() { return verifyPositiveWidthOp(*this, getType()); }
LogicalResult OrOp::verify() { return verifyPositiveWidthOp(*this, getType()); }
LogicalResult XorOp::verify() { return verifyPositiveWidthOp(*this, getType()); }
LogicalResult NotOp::verify() { return verifyPositiveWidthOp(*this, getType()); }

LogicalResult ShlOp::verify() {
  if (getBitWidth(getLhs().getType()) == 0 ||
      getBitWidth(getRhs().getType()) == 0)
    return emitOpError("shift operand bitwidth must be positive");
  return success();
}

LogicalResult ShrOp::verify() {
  if (getBitWidth(getLhs().getType()) == 0 ||
      getBitWidth(getRhs().getType()) == 0)
    return emitOpError("shift operand bitwidth must be positive");
  return success();
}

LogicalResult CmpOp::verify() {
  if (getBitWidth(getLhs().getType()) == 0)
    return emitOpError("comparison operand bitwidth must be positive");
  StringRef p = getPredicate();
  if (p != "eq" && p != "ne" && p != "ult" && p != "ule" && p != "ugt" &&
      p != "uge")
    return emitOpError("unknown comparison predicate '") << p << "'";
  return success();
}

LogicalResult ReduceOp::verify() {
  if (getBitWidth(getInput().getType()) == 0)
    return emitOpError("reduction operand bitwidth must be positive");
  StringRef k = getKind();
  if (k != "and" && k != "or" && k != "xor" && k != "nand" && k != "nor" &&
      k != "xnor")
    return emitOpError("unknown reduction kind '") << k << "'";
  return success();
}

LogicalResult MuxOp::verify() {
  return verifyPositiveWidthOp(*this, getType());
}

LogicalResult RegOp::verify() {
  if (getBitWidth(getResult().getType()) == 0)
    return emitOpError("register bitwidth must be positive");
  bool hasReset = static_cast<bool>(getReset());
  bool hasResetVal = static_cast<bool>(getResetValue());
  if (hasReset != hasResetVal)
    return emitOpError("reset and reset_value must both be present or absent");
  if (hasResetVal && getResetValue().getType() != getResult().getType())
    return emitOpError("reset_value type must match register type");
  return success();
}

#define GET_OP_CLASSES
#include "nsx/Dialect/NSX/NSX.cpp.inc" // IWYU pragma: keep
