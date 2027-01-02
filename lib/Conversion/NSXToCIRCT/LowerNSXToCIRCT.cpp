// SPDX-License-Identifier: Apache-2.0
#include "nsx/Conversion/NSXToCIRCT/LowerNSXToCIRCT.h"
#include "nsx/Dialect/NSX/NSXDialect.h"
#include "nsx/Dialect/NSX/NSXOps.h"

#include "circt/Dialect/Comb/CombDialect.h" // IWYU pragma: keep
#include "circt/Dialect/Comb/CombOps.h"
#include "circt/Dialect/HW/HWAttributes.h" // IWYU pragma: keep
#include "circt/Dialect/HW/HWDialect.h"    // IWYU pragma: keep
#include "circt/Dialect/HW/HWOps.h"
#include "circt/Dialect/SV/SVAttributes.h" // IWYU pragma: keep
#include "circt/Dialect/SV/SVDialect.h"    // IWYU pragma: keep
#include "circt/Dialect/SV/SVOps.h"
#include "circt/Dialect/Seq/SeqDialect.h" // IWYU pragma: keep
#include "circt/Dialect/Seq/SeqOps.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"             // IWYU pragma: keep
#include "llvm/Support/Casting.h"       // IWYU pragma: keep
#include "llvm/Support/LogicalResult.h" // IWYU pragma: keep
#include "llvm/Support/TypeName.h"      // IWYU pragma: keep
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/Location.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/IR/Types.h"
#include "mlir/IR/Value.h"
#include "mlir/IR/ValueRange.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassRegistry.h"
#include "mlir/Rewrite/FrozenRewritePatternSet.h"
#include "mlir/Support/LLVM.h"
#include "mlir/Support/LogicalResult.h"
#include "mlir/Support/TypeID.h"
#include "mlir/Transforms/DialectConversion.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

using namespace mlir;

namespace {

Value createZeroExtend(OpBuilder &builder, Location loc, Value val,
                       unsigned targetWidth) {
  unsigned inW = cast<IntegerType>(val.getType()).getWidth();
  if (inW == targetWidth)
    return val;
  if (inW > targetWidth)
    return circt::comb::ExtractOp::create(builder, loc, val, 0, targetWidth);
  unsigned padW = targetWidth - inW;
  auto padTy = builder.getIntegerType(padW);
  Value zeros = circt::hw::ConstantOp::create(builder, loc, padTy, 0);
  return circt::comb::ConcatOp::create(builder, loc, ValueRange{zeros, val});
}

struct ResizeOpLowering : public OpConversionPattern<nsx::ResizeOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::ResizeOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    Location loc = op.getLoc();
    Value input = adaptor.getInput();
    unsigned inW = cast<IntegerType>(input.getType()).getWidth();
    unsigned outW = cast<IntegerType>(op.getResult().getType()).getWidth();

    if (outW == inW) {
      rewriter.replaceOp(op, input);
      return success();
    }
    if (outW < inW) {
      // @req NSX-2.2-014
      // @req NSX-2.4-017
      rewriter.replaceOpWithNewOp<circt::comb::ExtractOp>(op, input, 0, outW);
      return success();
    }
    if (op.getIsSigned()) {
      // @req NSX-2.2-017
      // @req NSX-2.4-016
      Value signBit =
          circt::comb::ExtractOp::create(rewriter, loc, input, inW - 1, 1);
      unsigned padW = outW - inW;
      Value signExt =
          padW == 1
              ? signBit
              : circt::comb::ReplicateOp::create(rewriter, loc, signBit, padW)
                    .getResult();
      rewriter.replaceOpWithNewOp<circt::comb::ConcatOp>(
          op, ValueRange{signExt, input});
      return success();
    }
    // @req NSX-2.4-014
    // @req NSX-2.4-015
    rewriter.replaceOp(op, createZeroExtend(rewriter, loc, input, outW));
    return success();
  }
};

// @req NSX-2.4-007
struct SliceOpLowering : public OpConversionPattern<nsx::SliceOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::SliceOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    Location loc = op.getLoc();
    Value input = adaptor.getInput();
    int32_t msb = op.getMsbIdx();
    int32_t lsb = op.getLsbIdx();
    if (msb >= lsb) {
      int32_t width = msb - lsb + 1;
      rewriter.replaceOpWithNewOp<circt::comb::ExtractOp>(op, input, lsb,
                                                          width);
      return success();
    }
    SmallVector<Value> bits;
    for (int32_t idx = msb; idx <= lsb; ++idx) {
      bits.push_back(circt::comb::ExtractOp::create(rewriter, loc, input, idx,
                                                    1));
    }
    rewriter.replaceOpWithNewOp<circt::comb::ConcatOp>(op, bits);
    return success();
  }
};

// @req NSX-2.4-008
struct ConcatOpLowering : public OpConversionPattern<nsx::ConcatOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::ConcatOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    rewriter.replaceOpWithNewOp<circt::comb::ConcatOp>(op, adaptor.getInputs());
    return success();
  }
};

template <typename NSXOp, typename CombOp>
struct SimpleBinaryLowering : public OpConversionPattern<NSXOp> {
  using OpConversionPattern<NSXOp>::OpConversionPattern;

  LogicalResult
  matchAndRewrite(NSXOp op, typename NSXOp::Adaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    rewriter.replaceOpWithNewOp<CombOp>(op, adaptor.getLhs(), adaptor.getRhs());
    return success();
  }
};

// @req NSX-2.3-007
struct NotOpLowering : public OpConversionPattern<nsx::NotOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::NotOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    Location loc = op.getLoc();
    Value allOnes = circt::hw::ConstantOp::create(rewriter, loc,
                                                  op.getResult().getType(), -1);
    rewriter.replaceOpWithNewOp<circt::comb::XorOp>(op, adaptor.getInput(),
                                                    allOnes);
    return success();
  }
};

template <typename NSXOp, typename CombShiftOp>
struct ShiftOpLowering : public OpConversionPattern<NSXOp> {
  using OpConversionPattern<NSXOp>::OpConversionPattern;

  LogicalResult
  matchAndRewrite(NSXOp op, typename NSXOp::Adaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    Location loc = op.getLoc();
    Value lhs = adaptor.getLhs();
    Value rhs = adaptor.getRhs();
    unsigned lhsW = cast<IntegerType>(lhs.getType()).getWidth();
    unsigned rhsW = cast<IntegerType>(rhs.getType()).getWidth();
    unsigned maxW = std::max(lhsW, rhsW);
    Value extLhs = createZeroExtend(rewriter, loc, lhs, maxW);
    Value extRhs = createZeroExtend(rewriter, loc, rhs, maxW);
    Value shifted = CombShiftOp::create(rewriter, loc, extLhs, extRhs);
    if (maxW > lhsW)
      shifted = circt::comb::ExtractOp::create(rewriter, loc, shifted, 0, lhsW);
    rewriter.replaceOp(op, shifted);
    return success();
  }
};

struct CmpOpLowering : public OpConversionPattern<nsx::CmpOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::CmpOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    circt::comb::ICmpPredicate pred = circt::comb::ICmpPredicate::eq;
    StringRef p = op.getPredicate();
    if (p == "ne")
      pred = circt::comb::ICmpPredicate::ne;
    else if (p == "ult")
      pred = circt::comb::ICmpPredicate::ult;
    else if (p == "ule")
      pred = circt::comb::ICmpPredicate::ule;
    else if (p == "ugt")
      pred = circt::comb::ICmpPredicate::ugt;
    else if (p == "uge")
      pred = circt::comb::ICmpPredicate::uge;

    rewriter.replaceOpWithNewOp<circt::comb::ICmpOp>(
        op, pred, adaptor.getLhs(), adaptor.getRhs());
    return success();
  }
};

struct ReduceOpLowering : public OpConversionPattern<nsx::ReduceOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::ReduceOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    Location loc = op.getLoc();
    Value input = adaptor.getInput();
    Type inTy = input.getType();
    StringRef k = op.getKind();

    Value reduced;
    if (k == "and" || k == "nand") {
      Value allOnes = circt::hw::ConstantOp::create(rewriter, loc, inTy, -1);
      reduced = circt::comb::ICmpOp::create(
          rewriter, loc, circt::comb::ICmpPredicate::eq, input, allOnes);
    } else if (k == "or" || k == "nor") {
      Value zero = circt::hw::ConstantOp::create(rewriter, loc, inTy, 0);
      reduced = circt::comb::ICmpOp::create(
          rewriter, loc, circt::comb::ICmpPredicate::ne, input, zero);
    } else {
      reduced = circt::comb::ParityOp::create(rewriter, loc, input);
    }

    if (k == "nand" || k == "nor" || k == "xnor") {
      Value one = circt::hw::ConstantOp::create(rewriter, loc,
                                                rewriter.getI1Type(), 1);
      reduced = circt::comb::XorOp::create(rewriter, loc, reduced, one);
    }
    rewriter.replaceOp(op, reduced);
    return success();
  }
};

struct MuxOpLowering : public OpConversionPattern<nsx::MuxOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::MuxOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    rewriter.replaceOpWithNewOp<circt::comb::MuxOp>(
        op, adaptor.getCond(), adaptor.getTrueVal(), adaptor.getFalseVal());
    return success();
  }
};

struct RegOpLowering : public OpConversionPattern<nsx::RegOp> {
  using OpConversionPattern::OpConversionPattern;

  LogicalResult
  matchAndRewrite(nsx::RegOp op, OpAdaptor adaptor,
                  ConversionPatternRewriter &rewriter) const override {
    Location loc = op.getLoc();
    Value rawClk = adaptor.getClk();
    bool risingEdge =
        op.getRisingEdgeAttr() ? op.getRisingEdgeAttr().getValue() : true;
    StringRef regName = op.getName().value_or("reg");

    if (!adaptor.getReset() && op.getPowerOnZero()) {
      // Power-on-zero simulation register without reset
      auto svReg = circt::sv::RegOp::create(
          rewriter, loc, op.getResult().getType(),
          rewriter.getStringAttr(regName));
      Value zero = circt::hw::ConstantOp::create(
          rewriter, loc, op.getResult().getType(), 0);
      circt::sv::InitialOp::create(rewriter, loc, [&]() {
        circt::sv::BPAssignOp::create(rewriter, loc, svReg, zero);
      });
      auto edge = risingEdge ? circt::sv::EventControl::AtPosEdge
                             : circt::sv::EventControl::AtNegEdge;
      circt::sv::AlwaysFFOp::create(rewriter, loc, edge, rawClk, [&]() {
        circt::sv::IfOp::create(rewriter, loc, adaptor.getCe(), [&]() {
          circt::sv::PAssignOp::create(rewriter, loc, svReg,
                                       adaptor.getInput());
        });
      });
      rewriter.replaceOpWithNewOp<circt::sv::ReadInOutOp>(op, svReg);
      return success();
    }

    if (!risingEdge) {
      Value one = circt::hw::ConstantOp::create(rewriter, loc,
                                                rewriter.getI1Type(), 1);
      rawClk = circt::comb::XorOp::create(rewriter, loc, rawClk, one);
    }
    Value clk = circt::seq::ToClockOp::create(rewriter, loc, rawClk);

    if (!adaptor.getReset()) {
      // @req NSX-3.1-011
      rewriter.replaceOpWithNewOp<circt::seq::CompRegClockEnabledOp>(
          op, adaptor.getInput(), clk, adaptor.getCe(), regName);
      return success();
    }

    Value rawRst = adaptor.getReset();
    bool activeHigh =
        op.getActiveHighAttr() ? op.getActiveHighAttr().getValue() : true;
    if (!activeHigh) {
      Value one = circt::hw::ConstantOp::create(rewriter, loc,
                                                rewriter.getI1Type(), 1);
      rawRst = circt::comb::XorOp::create(rewriter, loc, rawRst, one);
    }

    if (!op.getIsAsync()) {
      // @req NSX-3.1-009
      // @req NSX-6.1-010
      rewriter.replaceOpWithNewOp<circt::seq::CompRegClockEnabledOp>(
          op, adaptor.getInput(), clk, adaptor.getCe(), rawRst,
          adaptor.getResetValue(), regName);
      return success();
    }

    // @req NSX-3.1-010
    // @req NSX-6.1-009
    Value dummy = circt::hw::ConstantOp::create(rewriter, loc,
                                                op.getResult().getType(), 0);
    auto nameAttr = rewriter.getStringAttr(regName);
    auto firreg = circt::seq::FirRegOp::create(
        rewriter, loc, dummy, clk, nameAttr, rawRst, adaptor.getResetValue(),
        circt::hw::InnerSymAttr(), /*isAsync=*/true);
    Value nextVal = circt::comb::MuxOp::create(
        rewriter, loc, adaptor.getCe(), adaptor.getInput(), firreg.getResult());
    rewriter.modifyOpInPlace(firreg, [&]() {
      firreg.getNextMutable().set(nextVal);
    });
    rewriter.eraseOp(dummy.getDefiningOp());
    rewriter.replaceOp(op, firreg.getResult());
    return success();
  }
};

struct LowerNSXToCIRCTPass
    : public PassWrapper<LowerNSXToCIRCTPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(LowerNSXToCIRCTPass)

  StringRef getArgument() const override { return "lower-nsx-to-circt"; }
  StringRef getDescription() const override {
    return "Lower NSX dialect operations to CIRCT hw, comb, and seq dialects";
  }

  void getDependentDialects(DialectRegistry &registry) const override {
    registry.insert<circt::hw::HWDialect, circt::comb::CombDialect,
                    circt::seq::SeqDialect, circt::sv::SVDialect>();
  }

  void runOnOperation() override {
    MLIRContext *ctx = &getContext();
    ConversionTarget target(*ctx);
    target.addLegalDialect<circt::hw::HWDialect, circt::comb::CombDialect,
                           circt::seq::SeqDialect, circt::sv::SVDialect>();
    target.addLegalOp<ModuleOp>();
    target.addIllegalDialect<nsx::NSXDialect>();

    RewritePatternSet patterns(ctx);
    // @req NSX-2.3-004
    // @req NSX-2.3-005
    // @req NSX-2.3-008
    patterns.add<ResizeOpLowering, SliceOpLowering, ConcatOpLowering,
                 SimpleBinaryLowering<nsx::AddOp, circt::comb::AddOp>,
                 SimpleBinaryLowering<nsx::SubOp, circt::comb::SubOp>,
                 SimpleBinaryLowering<nsx::MulOp, circt::comb::MulOp>,
                 SimpleBinaryLowering<nsx::AndOp, circt::comb::AndOp>,
                 SimpleBinaryLowering<nsx::OrOp, circt::comb::OrOp>,
                 SimpleBinaryLowering<nsx::XorOp, circt::comb::XorOp>,
                 NotOpLowering,
                 ShiftOpLowering<nsx::ShlOp, circt::comb::ShlOp>,
                 ShiftOpLowering<nsx::ShrOp, circt::comb::ShrUOp>,
                 CmpOpLowering, ReduceOpLowering, MuxOpLowering,
                 RegOpLowering>(ctx);

    if (failed(applyPartialConversion(getOperation(), target,
                                      std::move(patterns))))
      signalPassFailure();
  }
};

} // namespace

namespace nsx {

std::unique_ptr<mlir::Pass> createLowerNSXToCIRCTPass() {
  return std::make_unique<LowerNSXToCIRCTPass>();
}

void registerLowerNSXToCIRCTPass() {
  mlir::PassRegistration<LowerNSXToCIRCTPass>();
}

} // namespace nsx
