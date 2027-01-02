// SPDX-License-Identifier: Apache-2.0
#include "nsx/CodeGen/MLIRGen.h"
#include "nsx/Dialect/NSX/NSXDialect.h"
#include "nsx/Dialect/NSX/NSXOps.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"

#include "circt/Dialect/Comb/CombDialect.h"
#include "circt/Dialect/HW/HWAttributes.h" // IWYU pragma: keep
#include "circt/Dialect/HW/HWDialect.h"    // IWYU pragma: keep
#include "circt/Dialect/HW/HWOps.h"
#include "circt/Dialect/HW/HWTypes.h"
#include "circt/Dialect/HW/PortImplementation.h"
#include "circt/Dialect/SV/SVAttributes.h" // IWYU pragma: keep
#include "circt/Dialect/SV/SVDialect.h"    // IWYU pragma: keep
#include "circt/Dialect/SV/SVOps.h"
#include "circt/Dialect/Seq/SeqDialect.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h" // IWYU pragma: keep
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include "mlir/IR/Attributes.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Location.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OpDefinition.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Types.h"
#include "mlir/IR/Value.h"
#include "mlir/IR/ValueRange.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory> // IWYU pragma: keep
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::codegen {

using namespace nsx::fe;

namespace {

class ModuleMLIRBuilder {
public:
  ModuleMLIRBuilder(mlir::OpBuilder &builder, const CoreModule &mod,
                    std::vector<std::string> *codegenReqs = nullptr)
      : b_(builder), mod_(mod), codegenReqs_(codegenReqs) {}

  void emit(std::set<std::string> &emittedExterns,
            std::unordered_map<std::string, mlir::Operation *> &externOps) {
    mlir::Location modLoc = resolveModuleLoc();
    emitExternDeclarations(modLoc, emittedExterns, externOps);

    llvm::SmallVector<circt::hw::PortInfo> ports;
    llvm::SmallVector<mlir::Location> portLocs;
    if (!mod_.ports.empty()) {
      // @req NSX-0.1-003
      // @req NSX-0.1-004
      addCodegenReq("NSX-0.1-003");
      addCodegenReq("NSX-0.1-004");
    }
    buildHWPortList(mod_.ports, ports, portLocs);

    auto hwMod = circt::hw::HWModuleOp::create(
        b_, modLoc, svIdentAttr(mod_.name), ports);
    if (!portLocs.empty())
      hwMod.setAllPortLocs(portLocs);

    mlir::Block *body = hwMod.getBodyBlock();
    mlir::OpBuilder::InsertionGuard guard(b_);
    b_.setInsertionPointToStart(body);

    bindModulePortsAndInouts(body);

    std::vector<RegOps> emittedRegs = createPlaceholderRegisters();
    std::vector<ExtInstOps> emittedExtInsts =
        createPlaceholderExternInstances(externOps);
    createMemories();
    emitWires();

    auto modEdge = (mod_.config.clockEdge == ClockEdge::Rising)
                       ? circt::sv::EventControl::AtPosEdge
                       : circt::sv::EventControl::AtNegEdge;
    std::vector<RegConflictWarn> emittedRegWarnings =
        patchRegisters(emittedRegs);
    if (mod_.config.target == CompileTarget::Sim &&
        !emittedRegWarnings.empty()) {
      emitSimRegConflictWarnings(emittedRegWarnings, modEdge);
    }

    patchExternInstanceInputs(emittedExtInsts);
    emitSyncMemoryWrites(modEdge);
    emitSimTasks(modLoc, modEdge);
    emitModuleOutputs(body);
  }

private:
  struct RegOps {
    nsx::RegOp regOp;
    mlir::Value dummyIn;
    mlir::Value dummyClk;
    mlir::Value dummyCe;
    mlir::Value dummyRst;
  };

  struct ExtInstOps {
    circt::hw::InstanceOp instOp;
    std::vector<mlir::Value> dummyInputs;
    const CoreExternInstance *ext = nullptr;
  };

  struct RegConflictWarn {
    mlir::Value clk;
    mlir::Value cond;
    mlir::Location loc;
    std::string label;
    bool isFsmState = false;
  };

  struct EmittedMemWr {
    mlir::Value en;
    mlir::Value addr;
    mlir::Value data;
    mlir::Value origAddr;
    mlir::Location loc;
    unsigned origAddrW = 0;
  };

  struct EmittedSimTask {
    const CoreSimTask *task = nullptr;
    mlir::Value guard;
    llvm::SmallVector<mlir::Value> args;
    mlir::Location loc;
    mlir::Value monitorPack;
    int monitorIdx = -1;
  };

  struct MultiWriteRegCtx {
    mlir::Location loc;
    mlir::Type ty;
    mlir::Value actualClk;
  };

  struct RegWriteDrive {
    mlir::Value ce;
    mlir::Value data;
  };

  struct ConstBitsSpec {
    unsigned width = 0;
    llvm::StringRef hexVal;
    llvm::StringRef zMaskHex;
    bool hasZ = false;
    llvm::StringRef xMaskHex;
    bool hasX = false;
  };

  mlir::StringAttr svIdentAttr(const std::string &ident) {
    if (mod_.config.compatMode == CompatMode::Nsl &&
        isNonNslReservedWord231(ident)) {
      return b_.getStringAttr("__nsx_svkw_" + ident);
    }
    return b_.getStringAttr(ident);
  }

  mlir::Location resolveModuleLoc() {
    std::string modFile;
    auto pickFile = [&](const auto &vec) {
      if (!modFile.empty())
        return;
      for (const auto &item : vec) {
        if (!item.loc.file.empty()) {
          modFile = item.loc.file;
          return;
        }
      }
    };
    pickFile(mod_.ports);
    pickFile(mod_.registers);
    pickFile(mod_.wires);
    pickFile(mod_.outputs);
    pickFile(mod_.memories);
    pickFile(mod_.externalInstances);
    if (modFile.empty())
      modFile = mod_.name;
    return mlir::FileLineColLoc::get(b_.getStringAttr(modFile), 1, 1);
  }

  void emitExternDeclarations(
      mlir::Location modLoc, std::set<std::string> &emittedExterns,
      std::unordered_map<std::string, mlir::Operation *> &externOps) {
    for (const auto &ext : mod_.externalInstances) {
      if (!emittedExterns.insert(ext.moduleName).second)
        continue;
      llvm::SmallVector<circt::hw::PortInfo> extPorts;
      llvm::SmallVector<mlir::Location> extPortLocs;
      buildHWPortList(ext.ports, extPorts, extPortLocs);
      llvm::SmallVector<mlir::Attribute> pDecls;
      for (const auto &p : ext.params) {
        mlir::Type pty =
            p.isString
                ? mlir::Type(circt::hw::StringType::get(b_.getContext()))
                : mlir::Type(b_.getI32Type());
        pDecls.push_back(circt::hw::ParamDeclAttr::get(
            b_.getContext(), svIdentAttr(p.name), pty, mlir::Attribute()));
      }
      auto extOp = circt::hw::HWModuleExternOp::create(
          b_, modLoc, svIdentAttr(ext.moduleName), extPorts,
          llvm::StringRef(), b_.getArrayAttr(pDecls));
      if (!extPortLocs.empty())
        extOp.setAllPortLocs(extPortLocs);
      externOps[ext.moduleName] = extOp.getOperation();
    }
  }

  void bindModulePortsAndInouts(mlir::Block *body) {
    size_t inIdx = 0;
    for (const auto &p : mod_.ports) {
      if (p.dir == CorePort::Dir::Input) {
        env_[p.name] = body->getArgument(inIdx++);
      } else if (p.dir == CorePort::Dir::Inout) {
        inoutArgs_[p.name] = body->getArgument(inIdx++);
      }
    }
    for (const auto &io : mod_.inouts)
      inoutMap_[io.name] = &io;
  }

  void recordRegisterResetReqs(const CoreReg &r) {
    if (r.hasInit && r.hasReset) {
      // @req NSX-6.2-002
      addCodegenReq("NSX-6.2-002");
      if (mod_.config.resetMode == ResetMode::Async) {
        // @req NSX-6.1-009
        addCodegenReq("NSX-6.1-009");
      } else {
        // @req NSX-6.1-010
        addCodegenReq("NSX-6.1-010");
      }
    } else if (!r.hasInit) {
      // @req NSX-2.1-006
      // @req NSX-6.1-014
      addCodegenReq("NSX-2.1-006");
      addCodegenReq("NSX-6.1-014");
    }
    if (r.hasReset) {
      if (mod_.config.resetPolarity == ResetPolarity::ActiveHigh) {
        // @req NSX-6.1-007
        addCodegenReq("NSX-6.1-007");
      } else {
        // @req NSX-6.1-008
        addCodegenReq("NSX-6.1-008");
      }
    }
  }

  std::vector<RegOps> createPlaceholderRegisters() {
    // Create registers with placeholder clk/reset/input/ce so combinational
    // expressions can reference registers and drive child clocks/resets.
    std::vector<RegOps> emittedRegs;
    if (!mod_.registers.empty()) {
      // @req NSX-6.1-001
      addCodegenReq("NSX-6.1-001");
      // @req NSX-6.2-008
      addCodegenReq("NSX-6.2-008");
    }
    emittedRegs.reserve(mod_.registers.size());
    for (const auto &r : mod_.registers) {
      mlir::Location rLoc = toLoc(r.loc, r.reqIds);
      auto ty = b_.getIntegerType(r.width);
      mlir::Value dummyIn = circt::hw::ConstantOp::create(b_, rLoc, ty, 0);
      mlir::Value dummyClk =
          circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
      mlir::Value dummyCe =
          circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
      recordRegisterResetReqs(r);

      mlir::Value dummyRst = {};
      mlir::Value initV = {};
      if (r.hasInit && r.hasReset) {
        dummyRst = circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
        ConstBitsSpec initSpec{r.width,    r.initHexVal, r.initZMaskHex,
                               r.initHasZ, "0",          false};
        initV = emitConstBits(initSpec, rLoc);
      }
      mlir::UnitAttr asyncAttr =
          (r.hasInit && r.hasReset && mod_.config.resetMode == ResetMode::Async)
              ? b_.getUnitAttr()
              : nullptr;
      mlir::UnitAttr powerOnZeroAttr =
          (!r.hasReset && r.powerOnZero) ? b_.getUnitAttr() : nullptr;
      auto regOp = nsx::RegOp::create(
          b_, rLoc, ty, dummyIn, dummyClk, dummyCe, dummyRst, initV,
          svIdentAttr(r.name), asyncAttr, powerOnZeroAttr,
          b_.getBoolAttr(mod_.config.resetPolarity ==
                         ResetPolarity::ActiveHigh),
          b_.getBoolAttr(mod_.config.clockEdge == ClockEdge::Rising));
      env_[r.name] = regOp.getResult();
      emittedRegs.push_back({regOp, dummyIn, dummyClk, dummyCe, dummyRst});
    }
    return emittedRegs;
  }

  std::vector<ExtInstOps> createPlaceholderExternInstances(
      const std::unordered_map<std::string, mlir::Operation *> &externOps) {
    std::vector<ExtInstOps> emittedExtInsts;
    emittedExtInsts.reserve(mod_.externalInstances.size());
    for (const auto &ext : mod_.externalInstances) {
      mlir::Operation *extModOp = externOps.at(ext.moduleName);
      mlir::Location eLoc = toLoc(ext.loc, ext.reqIds);
      llvm::SmallVector<mlir::Value> dInputs;
      std::vector<mlir::Value> dummyVec;
      for (const auto &ep : ext.ports) {
        if (ep.dir == CorePort::Dir::Input) {
          mlir::Value dv = circt::hw::ConstantOp::create(
              b_, eLoc, b_.getIntegerType(ep.width), 0);
          dInputs.push_back(dv);
          dummyVec.push_back(dv);
        } else if (ep.dir == CorePort::Dir::Inout) {
          auto wo = circt::sv::WireOp::create(b_, eLoc,
                                              b_.getIntegerType(ep.width));
          dInputs.push_back(wo.getResult());
        }
      }
      llvm::SmallVector<mlir::Attribute> pArgs;
      for (const auto &p : ext.params) {
        // @req NSX-1.5-011
        addCodegenReq("NSX-1.5-011");
        mlir::Type pty =
            p.isString
                ? mlir::Type(circt::hw::StringType::get(b_.getContext()))
                : mlir::Type(b_.getI32Type());
        mlir::Attribute pval =
            p.isString
                ? mlir::Attribute(mlir::StringAttr::get(p.strVal, pty))
                : mlir::Attribute(
                      b_.getI32IntegerAttr(static_cast<int32_t>(p.intVal)));
        pArgs.push_back(circt::hw::ParamDeclAttr::get(
            b_.getContext(), svIdentAttr(p.name), pty, pval));
      }
      auto instOp = circt::hw::InstanceOp::create(
          b_, eLoc, extModOp, svIdentAttr(ext.instName), dInputs,
          b_.getArrayAttr(pArgs));
      size_t resIdx = 0;
      for (const auto &ow : ext.outputWires) {
        if (resIdx < instOp.getNumResults())
          env_[ow.second] = instOp.getResult(resIdx++);
      }
      emittedExtInsts.push_back({instOp, std::move(dummyVec), &ext});
    }
    return emittedExtInsts;
  }

  void createMemories() {
    // Create unpacked array memories (before wires so async MemRead can read them)
    for (const auto &m : mod_.memories) {
      mlir::Location mLoc = toLoc(m.loc, m.reqIds);
      auto elemTy = b_.getIntegerType(m.width);
      auto arrTy = circt::hw::UnpackedArrayType::get(elemTy, m.depth);
      auto memOp =
          circt::sv::RegOp::create(b_, mLoc, arrTy, svIdentAttr(m.name));
      memOps_[m.name] = memOp;
      memDepths_[m.name] = m.depth;

      if (!m.hasInit)
        continue;
      unsigned addrIdxW =
          std::max(1U, llvm::Log2_32_Ceil(std::max(2U, m.depth)));
      circt::sv::InitialOp::create(b_, mLoc, [&]() {
        for (unsigned k = 0; k < m.depth; ++k) {
          mlir::Value idxConst =
              circt::hw::ConstantOp::create(b_, mLoc, llvm::APInt(addrIdxW, k));
          ConstBitsSpec initSpec{m.width,
                                 m.initHexVals[k],
                                 m.initZMaskHexVals[k],
                                 m.initHasZVals[k],
                                 "0",
                                 false};
          mlir::Value valConst = emitConstBits(initSpec, mLoc);
          mlir::Value slot =
              circt::sv::ArrayIndexInOutOp::create(b_, mLoc, memOp, idxConst);
          circt::sv::BPAssignOp::create(b_, mLoc, slot, valConst);
        }
      });
    }
  }

  void emitWires() {
    // Lower topologically ordered wires (and top-level inout ports)
    // @req NSX-5.3-035
    // @req NSX-5.3-036
    if (!mod_.wires.empty()) {
      // @req NSX-6.2-003
      // @req NSX-6.2-004
      addCodegenReq("NSX-6.2-003");
      addCodegenReq("NSX-6.2-004");
    }
    const std::string resolvedSuffix = "__resolved";
    for (const auto &w : mod_.wires) {
      mlir::Location wLoc = toLoc(w.loc, w.reqIds);
      if (w.name.size() > resolvedSuffix.size() &&
          w.name.compare(w.name.size() - resolvedSuffix.size(),
                         resolvedSuffix.size(), resolvedSuffix) == 0) {
        std::string ioName =
            w.name.substr(0, w.name.size() - resolvedSuffix.size());
        if (inoutArgs_.count(ioName)) {
          mlir::Value ioArg = inoutArgs_.at(ioName);
          auto ioIt = inoutMap_.find(ioName);
          if (ioIt != inoutMap_.end()) {
            for (const auto &d : ioIt->second->drives) {
              circt::sv::AssignOp::create(b_, wLoc, ioArg, emitExpr(*d.value));
            }
          }
          env_[w.name] = circt::sv::ReadInOutOp::create(b_, wLoc, ioArg);
          continue;
        }
      }
      mlir::Value wVal = emitGuardedList(w.drives, w.width, wLoc);
      if (isWireSymbolPreservedInSv(mod_.config, w.name)) {
        mlir::StringAttr symName = svIdentAttr(w.name);
        auto namedWire = circt::sv::WireOp::create(
            b_, wLoc, b_.getIntegerType(w.width), symName,
            circt::hw::InnerSymAttr::get(symName));
        circt::sv::AssignOp::create(b_, wLoc, namedWire.getResult(), wVal);
        env_[w.name] =
            circt::sv::ReadInOutOp::create(b_, wLoc, namedWire.getResult());
      } else {
        env_[w.name] = wVal;
      }
    }
  }

  mlir::Value resolveSignalOrZeroI1(const std::string &sigName,
                                    mlir::Location loc) {
    auto it = env_.find(sigName);
    if (it != env_.end())
      return it->second;
    return circt::hw::ConstantOp::create(b_, loc, b_.getI1Type(), 0);
  }

  mlir::Value buildBalancedOrTree(const std::vector<mlir::Value> &terms,
                                  mlir::Location loc) {
    if (terms.empty())
      return {};
    std::vector<mlir::Value> cur = terms;
    while (cur.size() > 1) {
      std::vector<mlir::Value> next;
      next.reserve((cur.size() + 1) / 2);
      for (size_t i = 0; i < cur.size(); i += 2) {
        if (i + 1 < cur.size())
          next.push_back(nsx::OrOp::create(b_, loc, cur[i], cur[i + 1]));
        else
          next.push_back(cur[i]);
      }
      cur = std::move(next);
    }
    return cur[0];
  }

  mlir::Value buildPairwiseOrOfAnds(const std::vector<mlir::Value> &guards,
                                    mlir::Location loc) {
    mlir::Value conflictCond = {};
    for (size_t ii = 0; ii < guards.size(); ++ii) {
      for (size_t jj = ii + 1; jj < guards.size(); ++jj) {
        mlir::Value pair = nsx::AndOp::create(b_, loc, guards[ii], guards[jj]);
        conflictCond =
            conflictCond
                ? nsx::OrOp::create(b_, loc, conflictCond, pair).getResult()
                : pair;
      }
    }
    return conflictCond;
  }

  RegWriteDrive emitMultiWriteRegisterLogic(
      const CoreReg &r, const MultiWriteRegCtx &ctx,
      const std::string &rRstName,
      std::vector<RegConflictWarn> &emittedRegWarnings) {
    addCodegenReq("NSX-6.1-011");
    addCodegenReq("NSX-6.1-012");
    addCodegenReq("NSX-6.2-006");
    addCodegenReq("NSX-6.2-007");

    std::vector<mlir::Value> guards;
    std::vector<mlir::Value> vals;
    guards.reserve(r.writes.size());
    vals.reserve(r.writes.size());
    for (const auto &wr : r.writes) {
      guards.push_back(emitExpr(*wr.guard));
      vals.push_back(emitExpr(*wr.value));
    }
    if (mod_.config.target != CompileTarget::Sim && r.isProcFormalReg) {
      // @req NSX-2.1-006
      addCodegenReq("NSX-2.1-006");
      mlir::Value zero = circt::hw::ConstantOp::create(b_, ctx.loc, ctx.ty, 0);
      std::vector<mlir::Value> maskedVals;
      maskedVals.reserve(r.writes.size());
      for (size_t k = 0; k < r.writes.size(); ++k) {
        maskedVals.push_back(
            nsx::MuxOp::create(b_, ctx.loc, guards[k], vals[k], zero));
      }
      RegWriteDrive drive{};
      drive.ce = buildBalancedOrTree(guards, ctx.loc);
      drive.data = buildBalancedOrTree(maskedVals, ctx.loc);
      return drive;
    }
    RegWriteDrive drive{};
    for (size_t k = r.writes.size(); k-- > 0;) {
      if (!drive.ce) {
        drive.ce = guards[k];
        drive.data = vals[k];
      } else {
        drive.ce = nsx::OrOp::create(b_, ctx.loc, guards[k], drive.ce);
        drive.data =
            nsx::MuxOp::create(b_, ctx.loc, guards[k], vals[k], drive.data);
      }
    }

    mlir::Value conflictCond = buildPairwiseOrOfAnds(guards, ctx.loc);
    if (!conflictCond)
      return drive;
    addCodegenReq("NSX-2.1-006");
    mlir::Value xConst = circt::sv::ConstantXOp::create(b_, ctx.loc, ctx.ty);
    drive.data =
        nsx::MuxOp::create(b_, ctx.loc, conflictCond, xConst, drive.data);
    if (mod_.config.target != CompileTarget::Sim)
      return drive;

    mlir::Value warnCond = conflictCond;
    if (r.hasReset && env_.count(rRstName) > 0) {
      mlir::Value rRstVal = env_.at(rRstName);
      mlir::Value notReset =
          (mod_.config.resetPolarity == ResetPolarity::ActiveHigh)
              ? nsx::NotOp::create(b_, ctx.loc, rRstVal).getResult()
              : rRstVal;
      warnCond = nsx::AndOp::create(b_, ctx.loc, warnCond, notReset);
    }
    std::string label = r.displayName.empty() ? r.name : r.displayName;
    emittedRegWarnings.push_back(
        {ctx.actualClk, warnCond, ctx.loc, std::move(label), r.isFsmState});
    return drive;
  }

  std::vector<RegConflictWarn> patchRegisters(std::vector<RegOps> &emittedRegs) {
    std::vector<RegConflictWarn> emittedRegWarnings;
    for (size_t i = 0; i < mod_.registers.size(); ++i) {
      const auto &r = mod_.registers[i];
      auto &ro = emittedRegs[i];
      mlir::Location rLoc = ro.regOp.getLoc();
      auto ty = b_.getIntegerType(r.width);

      const std::string &rClkName =
          r.clockSignal.empty() ? mod_.config.clockName : r.clockSignal;
      mlir::Value actualClk = resolveSignalOrZeroI1(rClkName, rLoc);
      ro.regOp.getClkMutable().set(actualClk);
      ro.dummyClk.getDefiningOp()->erase();

      const std::string &rRstName =
          r.resetSignal.empty() ? mod_.config.resetName : r.resetSignal;
      if (ro.dummyRst) {
        mlir::Value actualRst = resolveSignalOrZeroI1(rRstName, rLoc);
        ro.regOp.getResetMutable().assign(actualRst);
        ro.dummyRst.getDefiningOp()->erase();
      }

      mlir::Value ce;
      mlir::Value data;
      if (r.writes.empty()) {
        // @req NSX-6.1-012
        addCodegenReq("NSX-6.1-012");
        ce = circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
        data = circt::hw::ConstantOp::create(b_, rLoc, ty, 0);
      } else if (r.writes.size() == 1) {
        // @req NSX-6.1-011
        // @req NSX-6.1-012
        // @req NSX-6.2-006
        // @req NSX-6.2-007
        addCodegenReq("NSX-6.1-011");
        addCodegenReq("NSX-6.1-012");
        addCodegenReq("NSX-6.2-006");
        addCodegenReq("NSX-6.2-007");
        ce = emitExpr(*r.writes[0].guard);
        data = emitExpr(*r.writes[0].value);
      } else {
        MultiWriteRegCtx ctx{rLoc, ty, actualClk};
        RegWriteDrive drive =
            emitMultiWriteRegisterLogic(r, ctx, rRstName, emittedRegWarnings);
        ce = drive.ce;
        data = drive.data;
      }
      ro.regOp.getInputMutable().set(data);
      ro.regOp.getCeMutable().set(ce);
      ro.dummyIn.getDefiningOp()->erase();
      ro.dummyCe.getDefiningOp()->erase();
    }
    return emittedRegWarnings;
  }

  void emitSimRegConflictWarnings(
      const std::vector<RegConflictWarn> &emittedRegWarnings,
      circt::sv::EventControl modEdge) {
    for (const auto &rw : emittedRegWarnings) {
      std::string msg;
      llvm::raw_string_ostream os(msg);
      if (rw.isFsmState) {
        // @req NSX-4.3-015
        addCodegenReq("NSX-4.3-015");
        os << "NSX runtime warning [NSX-4.3-015]: simultaneous transitions to "
              "distinct states in FSM '"
           << rw.label << "'";
      } else {
        // @req NSX-3.2-018
        // @req NSX-5.3-021
        addCodegenReq("NSX-3.2-018");
        addCodegenReq("NSX-5.3-021");
        os << "NSX runtime warning [NSX-3.2-018]: simultaneous writes to "
              "register '"
           << rw.label << "'";
      }
      circt::sv::AlwaysFFOp::create(b_, rw.loc, modEdge, rw.clk, [&]() {
        circt::sv::IfOp::create(b_, rw.loc, rw.cond, [&]() {
          circt::sv::WarningProceduralOp::create(b_, rw.loc,
                                                 b_.getStringAttr(os.str()));
        });
      });
    }
  }

  void patchExternInstanceInputs(std::vector<ExtInstOps> &emittedExtInsts) {
    for (auto &ei : emittedExtInsts) {
      size_t inIdxPort = 0;
      for (const auto &ep : ei.ext->ports) {
        if (ep.dir == CorePort::Dir::Input) {
          mlir::Value val = circt::hw::ConstantOp::create(
              b_, ei.instOp.getLoc(), b_.getIntegerType(ep.width), 0);
          for (const auto &idrv : ei.ext->inputDrives) {
            if (idrv.first == ep.name && !idrv.second.empty()) {
              val =
                  emitGuardedList(idrv.second, ep.width, ei.instOp.getLoc());
              break;
            }
          }
          ei.instOp->setOperand(inIdxPort, val);
          ++inIdxPort;
        } else if (ep.dir == CorePort::Dir::Inout) {
          ++inIdxPort;
        }
      }
      for (mlir::Value dv : ei.dummyInputs)
        dv.getDefiningOp()->erase();
    }
  }

  mlir::Value buildMemWriteHazardCond(
      const CoreMem &m, mlir::Location mLoc, unsigned addrIdxW,
      const llvm::SmallVectorImpl<EmittedMemWr> &emWrites) {
    if (mod_.config.target != CompileTarget::Sim || emWrites.size() < 2)
      return {};
    // @req NSX-5.3-032
    addCodegenReq("NSX-5.3-032");
    mlir::Value memHazardCond = {};
    for (size_t ii = 0; ii < emWrites.size(); ++ii) {
      for (size_t jj = ii + 1; jj < emWrites.size(); ++jj) {
        unsigned cmpW = std::max(
            {emWrites[ii].origAddrW, emWrites[jj].origAddrW, addrIdxW + 1});
        mlir::Value extAi = emWrites[ii].origAddr;
        if (emWrites[ii].origAddrW < cmpW)
          extAi = nsx::ResizeOp::create(b_, mLoc, b_.getIntegerType(cmpW),
                                        extAi, false);
        mlir::Value extAj = emWrites[jj].origAddr;
        if (emWrites[jj].origAddrW < cmpW)
          extAj = nsx::ResizeOp::create(b_, mLoc, b_.getIntegerType(cmpW),
                                        extAj, false);
        mlir::Value depthConst =
            circt::hw::ConstantOp::create(b_, mLoc, llvm::APInt(cmpW, m.depth));
        mlir::Value inBounds = nsx::CmpOp::create(
            b_, mLoc, b_.getI1Type(), b_.getStringAttr("ult"), extAi,
            depthConst);
        mlir::Value sameAddr =
            nsx::CmpOp::create(b_, mLoc, b_.getI1Type(), b_.getStringAttr("eq"),
                               extAi, extAj);
        mlir::Value bothEn =
            nsx::AndOp::create(b_, mLoc, emWrites[ii].en, emWrites[jj].en);
        mlir::Value addrMatch =
            nsx::AndOp::create(b_, mLoc, sameAddr, inBounds);
        mlir::Value pairHaz = nsx::AndOp::create(b_, mLoc, bothEn, addrMatch);
        memHazardCond =
            memHazardCond
                ? nsx::OrOp::create(b_, mLoc, memHazardCond, pairHaz)
                      .getResult()
                : pairHaz;
      }
    }
    return memHazardCond;
  }

  void emitSingleMemoryWrites(const CoreMem &m,
                              circt::sv::EventControl modEdge) {
    mlir::Location mLoc = toLoc(m.loc, m.reqIds);
    auto memOp = memOps_.at(m.name);
    unsigned addrIdxW =
        std::max(1U, llvm::Log2_32_Ceil(std::max(2U, m.depth)));
    const std::string &mClkName =
        m.clockSignal.empty() ? mod_.config.clockName : m.clockSignal;
    mlir::Value mClkVal = resolveSignalOrZeroI1(mClkName, mLoc);

    const std::string &mRstName =
        m.resetSignal.empty() ? mod_.config.resetName : m.resetSignal;
    mlir::Value notReset = {};
    if (m.hasReset && env_.count(mRstName) > 0) {
      mlir::Value mRstVal = env_.at(mRstName);
      notReset = (mod_.config.resetPolarity == ResetPolarity::ActiveHigh)
                     ? nsx::NotOp::create(b_, mLoc, mRstVal).getResult()
                     : mRstVal;
    }

    llvm::SmallVector<EmittedMemWr> emWrites;
    for (const auto &wr : m.writes) {
      mlir::Location wLoc = toLoc(wr.loc, m.reqIds);
      mlir::Value g = emitExpr(*wr.guard);
      if (notReset)
        g = nsx::AndOp::create(b_, wLoc, g, notReset);
      mlir::Value origA = emitExpr(*wr.addr);
      mlir::Value a = origA;
      if (wr.addr->width < addrIdxW)
        a = nsx::ResizeOp::create(b_, wLoc, b_.getIntegerType(addrIdxW), a,
                                  false);
      mlir::Value d = emitExpr(*wr.data);
      emWrites.push_back({g, a, d, origA, wLoc, wr.addr->width});
    }

    mlir::Value memHazardCond =
        buildMemWriteHazardCond(m, mLoc, addrIdxW, emWrites);
    circt::sv::AlwaysFFOp::create(b_, mLoc, modEdge, mClkVal, [&]() {
      if (memHazardCond) {
        addCodegenReq("NSX-5.3-033");
        std::string errMsg;
        llvm::raw_string_ostream errOs(errMsg);
        errOs << "NSX runtime error [NSX-5.3-032]: memory write hazard on '"
              << m.name << "'";
        circt::sv::IfOp::create(b_, mLoc, memHazardCond, [&]() {
          circt::sv::ErrorProceduralOp::create(
              b_, mLoc, b_.getStringAttr(errOs.str()));
          // @req NSX-5.3-033
          circt::sv::FatalProceduralOp::create(b_, mLoc, 1);
        });
      }
      for (const auto &ew : emWrites) {
        circt::sv::IfOp::create(b_, ew.loc, ew.en, [&]() {
          mlir::Value slot =
              circt::sv::ArrayIndexInOutOp::create(b_, ew.loc, memOp, ew.addr);
          circt::sv::PAssignOp::create(b_, ew.loc, slot, ew.data);
        });
      }
    });
  }

  void emitSyncMemoryWrites(circt::sv::EventControl modEdge) {
    for (const auto &m : mod_.memories) {
      if (!m.writes.empty())
        emitSingleMemoryWrites(m, modEdge);
    }
  }

  static bool hasFormatSpecifier(const std::string &f) {
    return f.find("%b") != std::string::npos ||
           f.find("%o") != std::string::npos ||
           f.find("%d") != std::string::npos ||
           f.find("%x") != std::string::npos ||
           f.find("%c") != std::string::npos;
  }

  static bool isUnpaddedNumericFmtSpec(char ch) {
    switch (ch) {
    case 'b':
    case 'B':
    case 'o':
    case 'O':
    case 'd':
    case 'D':
    case 'x':
    case 'X':
    case 'h':
    case 'H':
      return true;
    default:
      return false;
    }
  }

  static std::string normalizeNsxFormatToSvFormat(const std::string &fmt) {
    std::string out;
    out.reserve(fmt.size() + 4U);
    for (size_t i = 0; i < fmt.size();) {
      if (fmt[i] != '%' || i + 1U >= fmt.size()) {
        out.push_back(fmt[i++]);
        continue;
      }
      if (fmt[i + 1U] == '%') {
        out += "%%";
        i += 2U;
        continue;
      }
      if (isUnpaddedNumericFmtSpec(fmt[i + 1U])) {
        out += "%0";
        out.push_back(fmt[i + 1U]);
        i += 2U;
        continue;
      }
      out.push_back(fmt[i++]);
    }
    return out;
  }

  std::string buildDisplayCall(const EmittedSimTask &et,
                               llvm::StringRef svName) {
    const auto &st = *et.task;
    if (st.hasFormat && hasFormatSpecifier(st.formatStr)) {
      // @req NSX-6.3-007
      addCodegenReq("NSX-6.3-007");
    }
    std::string fmt;
    llvm::raw_string_ostream os(fmt);
    os << '$' << svName << '(';
    if (st.hasFormat) {
      const std::string svFmt =
          (mod_.config.compatMode == CompatMode::Nsl)
              ? st.formatStr
              : normalizeNsxFormatToSvFormat(st.formatStr);
      os << '"' << escapeVerbatimSVString(svFmt) << '"';
      for (size_t ai = 0; ai < et.args.size(); ++ai)
        os << ", {{" << ai << "}}";
    }
    os << ");";
    return os.str();
  }

  EmittedSimTask prepareSimTask(const CoreSimTask &st, int &nextMonitorIdx) {
    mlir::Location tLoc = toLoc(st.loc, st.reqIds);
    mlir::Value tGuard = emitExpr(*st.guard);
    llvm::SmallVector<mlir::Value> tArgs;
    tArgs.reserve(st.args.size());
    for (const auto &arg : st.args)
      tArgs.push_back(emitExpr(*arg));

    int monIdx = -1;
    mlir::Value monPack = {};
    if (st.kind == "monitor" && !tArgs.empty()) {
      monIdx = nextMonitorIdx++;
      if (tArgs.size() == 1) {
        monPack = tArgs[0];
      } else {
        unsigned totalW = 0;
        for (mlir::Value v : tArgs)
          totalW += llvm::cast<mlir::IntegerType>(v.getType()).getWidth();
        monPack = nsx::ConcatOp::create(b_, tLoc, b_.getIntegerType(totalW),
                                        tArgs)
                      .getResult();
      }
      unsigned monW =
          llvm::cast<mlir::IntegerType>(monPack.getType()).getWidth();
      unsigned hiBit = monW > 0 ? monW - 1 : 0;
      std::string declStr;
      llvm::raw_string_ostream os(declStr);
      os << "wire [" << hiBit << ":0] __nsx_mon_cur_" << monIdx << " = {{0}};\n"
         << "reg __nsx_mon_armed_" << monIdx << ";\n"
         << "reg [" << hiBit << ":0] __nsx_mon_init_" << monIdx << ";\n"
         << "reg __nsx_mon_seeded_" << monIdx << ";\n"
         << "reg [" << hiBit << ":0] __nsx_mon_prev_" << monIdx << ";\n"
         << "initial begin\n"
         << "  __nsx_mon_armed_" << monIdx << " = 1'b0;\n"
         << "  __nsx_mon_seeded_" << monIdx << " = 1'b0;\n"
         << "end";
      circt::sv::VerbatimOp::create(b_, tLoc, b_.getStringAttr(os.str()),
                                    mlir::ValueRange{monPack});
    }
    return {&st, tGuard, std::move(tArgs), tLoc, monPack, monIdx};
  }

  void emitSingleClockedSimTask(const EmittedSimTask &et) {
    const auto &st = *et.task;
    auto emitFormatCall = [&](llvm::StringRef svName) {
      std::string fmt = buildDisplayCall(et, svName);
      circt::sv::VerbatimOp::create(b_, et.loc, b_.getStringAttr(fmt),
                                    et.args);
    };
    if (st.kind == "display") {
      // @req NSX-6.3-005
      addCodegenReq("NSX-6.3-005");
      emitFormatCall("display");
    } else if (st.kind == "write") {
      // @req NSX-6.3-035
      addCodegenReq("NSX-6.3-035");
      emitFormatCall("write");
    } else if (st.kind == "monitor") {
      // @req NSX-6.3-006
      addCodegenReq("NSX-6.3-006");
      if (et.monitorIdx >= 0) {
        std::string disp = buildDisplayCall(et, "display");
        std::string armStr;
        llvm::raw_string_ostream os(armStr);
        os << "if (!__nsx_mon_armed_" << et.monitorIdx << ") begin\n"
           << "  __nsx_mon_armed_" << et.monitorIdx << " <= 1'b1;\n"
           << "  __nsx_mon_init_" << et.monitorIdx << " <= __nsx_mon_cur_"
           << et.monitorIdx << ";\n"
           << "  " << disp << "\n"
           << "end";
        circt::sv::VerbatimOp::create(b_, et.loc, b_.getStringAttr(os.str()),
                                      et.args);
      } else {
        emitFormatCall("monitor");
      }
    } else if (st.kind == "finish") {
      // @req NSX-6.3-008
      addCodegenReq("NSX-6.3-008");
      if (st.hasFormat) {
        // @req NSX-6.3-009
        addCodegenReq("NSX-6.3-009");
        emitFormatCall("display");
      }
      circt::sv::FinishOp::create(b_, et.loc, 1);
    } else if (st.kind == "stop") {
      // @req NSX-6.3-011
      addCodegenReq("NSX-6.3-011");
      if (st.hasFormat)
        emitFormatCall("display");
      circt::sv::StopOp::create(b_, et.loc, 1);
    }
  }

  void emitMonitorWatchBlocks(const std::vector<EmittedSimTask> &emTasks) {
    for (const auto &et : emTasks) {
      if (et.monitorIdx < 0)
        continue;
      std::string disp = buildDisplayCall(et, "display");
      std::string watchStr;
      llvm::raw_string_ostream os(watchStr);
      os << "always @(__nsx_mon_armed_" << et.monitorIdx
         << " or __nsx_mon_cur_" << et.monitorIdx << ") begin\n"
         << "  if (__nsx_mon_armed_" << et.monitorIdx << ") begin\n"
         << "    if (!__nsx_mon_seeded_" << et.monitorIdx << ") begin\n"
         << "      __nsx_mon_seeded_" << et.monitorIdx << " = 1'b1;\n"
         << "      __nsx_mon_prev_" << et.monitorIdx << " = __nsx_mon_init_"
         << et.monitorIdx << ";\n"
         << "    end\n"
         << "    if (__nsx_mon_cur_" << et.monitorIdx
         << " !== __nsx_mon_prev_" << et.monitorIdx << ") begin\n"
         << "      __nsx_mon_prev_" << et.monitorIdx << " = __nsx_mon_cur_"
         << et.monitorIdx << ";\n"
         << "      " << disp << "\n"
         << "    end\n"
         << "  end\n"
         << "end";
      circt::sv::VerbatimOp::create(b_, et.loc, b_.getStringAttr(os.str()),
                                    et.args);
    }
  }

  mlir::Value resolveSimTaskClock(const CoreSimTask &st) const {
    if (!st.clockSignal.empty()) {
      auto it = env_.find(st.clockSignal);
      if (it != env_.end())
        return it->second;
    }
    return resolveModuleClock();
  }

  void emitSimTasks(mlir::Location modLoc, circt::sv::EventControl modEdge) {
    if (mod_.config.target != CompileTarget::Sim || mod_.simTasks.empty())
      return;
    // @req NSX-6.3-002
    addCodegenReq("NSX-6.3-002");
    if (!mod_.registers.empty()) {
      // @req NSX-6.3-037
      addCodegenReq("NSX-6.3-037");
    }

    std::vector<EmittedSimTask> emTasks;
    emTasks.reserve(mod_.simTasks.size());
    int nextMonitorIdx = 0;
    for (const auto &st : mod_.simTasks)
      emTasks.push_back(prepareSimTask(st, nextMonitorIdx));

    std::vector<mlir::Value> clkOrder;
    std::vector<std::vector<size_t>> tasksByClk;
    for (size_t idx = 0; idx < emTasks.size(); ++idx) {
      mlir::Value taskClk = resolveSimTaskClock(*emTasks[idx].task);
      if (!taskClk)
        continue;
      auto it = std::find(clkOrder.begin(), clkOrder.end(), taskClk);
      if (it == clkOrder.end()) {
        clkOrder.push_back(taskClk);
        tasksByClk.push_back({idx});
      } else {
        tasksByClk[static_cast<size_t>(it - clkOrder.begin())].push_back(idx);
      }
    }

    for (size_t g = 0; g < clkOrder.size(); ++g) {
      circt::sv::AlwaysFFOp::create(b_, modLoc, modEdge, clkOrder[g], [&]() {
        for (size_t idx : tasksByClk[g]) {
          const auto &et = emTasks[idx];
          circt::sv::IfOp::create(b_, et.loc, et.guard, [&]() {
            emitSingleClockedSimTask(et);
          });
        }
      });
    }
    emitMonitorWatchBlocks(emTasks);
  }

  void emitModuleOutputs(mlir::Block *body) {
    if (!mod_.ports.empty() || !mod_.outputs.empty()) {
      // @req NSX-6.2-001
      // @req NSX-6.2-005
      // @req NSX-6.2-009
      addCodegenReq("NSX-6.2-001");
      addCodegenReq("NSX-6.2-005");
      addCodegenReq("NSX-6.2-009");
    }
    if (!mod_.outputs.empty()) {
      // @req NSX-0.1-005
      addCodegenReq("NSX-0.1-005");
    }
    llvm::SmallVector<mlir::Value> outVals;
    llvm::SmallVector<mlir::Location> outLocs;
    for (const auto &o : mod_.outputs) {
      mlir::Location oLoc = toLoc(o.loc, o.reqIds);
      outLocs.push_back(oLoc);
      mlir::Value ov = emitGuardedList(o.drives, o.width, oLoc);
      env_[o.name] = ov;
      outVals.push_back(ov);
    }
    auto *term = body->getTerminator();
    term->setOperands(outVals);
    if (!outLocs.empty())
      term->setLoc(outLocs.size() == 1 ? outLocs[0] : b_.getFusedLoc(outLocs));
  }

  mlir::OpBuilder &b_;
  const CoreModule &mod_;
  std::vector<std::string> *codegenReqs_ = nullptr;
  void addCodegenReq(const char *id) {
    if (codegenReqs_)
      codegenReqs_->emplace_back(id);
  }
  std::unordered_map<std::string, mlir::Value> env_;
  std::unordered_map<std::string, mlir::Value> inoutArgs_;
  std::unordered_map<std::string, const CoreOutput *> inoutMap_;
  std::unordered_map<std::string, circt::sv::RegOp> memOps_;
  std::unordered_map<std::string, unsigned> memDepths_;

  static std::string escapeVerbatimSVString(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
      switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      case '{':
        out += "{{";
        break;
      case '}':
        out += "}}";
        break;
      default:
        out.push_back(static_cast<char>(c));
        break;
      }
    }
    return out;
  }

  mlir::Value resolveModuleClock() const {
    if (auto it = env_.find(mod_.config.clockName); it != env_.end())
      return it->second;
    for (const auto &r : mod_.registers) {
      if (!r.clockSignal.empty()) {
        if (auto it = env_.find(r.clockSignal); it != env_.end())
          return it->second;
      }
    }
    for (const auto &m : mod_.memories) {
      if (!m.clockSignal.empty()) {
        if (auto it = env_.find(m.clockSignal); it != env_.end())
          return it->second;
      }
    }
    return mlir::Value{};
  }

  void buildHWPortList(const std::vector<CorePort> &corePorts,
                       llvm::SmallVectorImpl<circt::hw::PortInfo> &hwPorts,
                       llvm::SmallVectorImpl<mlir::Location> &portLocs) {
    for (const auto &p : corePorts) {
      circt::hw::PortInfo pi;
      pi.name = svIdentAttr(p.name);
      mlir::Location pLoc = toLoc(p.loc, p.reqIds);
      pi.loc = pLoc;
      if (p.dir == CorePort::Dir::Inout) {
        pi.dir = circt::hw::ModulePort::Direction::Input;
        pi.type = circt::hw::InOutType::get(b_.getIntegerType(p.width));
      } else {
        pi.dir = (p.dir == CorePort::Dir::Input)
                     ? circt::hw::ModulePort::Direction::Input
                     : circt::hw::ModulePort::Direction::Output;
        pi.type = b_.getIntegerType(p.width);
      }
      hwPorts.push_back(pi);
      portLocs.push_back(pLoc);
    }
  }

  mlir::Location toLoc(const SourceLoc &sl,
                       const std::vector<std::string> &reqs) {
    mlir::Location base = mlir::FileLineColLoc::get(
        b_.getStringAttr(sl.file.empty() ? mod_.name : sl.file),
        static_cast<unsigned>(std::max(1, sl.line)),
        static_cast<unsigned>(std::max(1, sl.column)));
    if (reqs.empty())
      return base;
    llvm::SmallVector<mlir::Location> locs;
    locs.push_back(base);
    for (const auto &id : reqs)
      locs.push_back(mlir::NameLoc::get(b_.getStringAttr(id), base));
    return b_.getFusedLoc(locs);
  }

  mlir::Value emitGuardedList(const std::vector<CoreGuardedValue> &drives,
                              unsigned width, mlir::Location loc) {
    if (drives.empty()) {
      return circt::hw::ConstantOp::create(b_, loc, b_.getIntegerType(width),
                                           0);
    }
    if (drives.size() == 1 && drives[0].guard->kind == CoreExpr::Kind::Const &&
        drives[0].guard->hexVal == "1") {
      return emitExpr(*drives[0].value);
    }
    mlir::Value acc =
        circt::hw::ConstantOp::create(b_, loc, b_.getIntegerType(width), 0);
    for (size_t i = drives.size(); i-- > 0;) {
      mlir::Value g = emitExpr(*drives[i].guard);
      mlir::Value v = emitExpr(*drives[i].value);
      acc = nsx::MuxOp::create(b_, loc, g, v, acc);
    }
    return acc;
  }

  mlir::Value emitConstBits(const ConstBitsSpec &spec, mlir::Location loc) {
    llvm::APInt vAp(
        spec.width, spec.hexVal.empty() ? llvm::StringRef("0") : spec.hexVal,
        16);
    if (!spec.hasZ && !spec.hasX) {
      return circt::hw::ConstantOp::create(b_, loc, vAp);
    }
    llvm::APInt zAp(spec.width,
                    (spec.hasZ && !spec.zMaskHex.empty())
                        ? spec.zMaskHex
                        : llvm::StringRef("0"),
                    16);
    llvm::APInt xAp(spec.width,
                    (spec.hasX && !spec.xMaskHex.empty())
                        ? spec.xMaskHex
                        : llvm::StringRef("0"),
                    16);
    auto bitKind = [&](unsigned idx) -> int {
      if (xAp[idx])
        return 2;
      if (zAp[idx])
        return 1;
      return 0;
    };
    llvm::SmallVector<mlir::Value> msbFirstParts;
    int hi = static_cast<int>(spec.width) - 1;
    while (hi >= 0) {
      int k = bitKind(static_cast<unsigned>(hi));
      int lo = hi;
      while (lo > 0 && bitKind(static_cast<unsigned>(lo - 1)) == k)
        --lo;
      auto runW = static_cast<unsigned>(hi - lo + 1);
      auto ty = b_.getIntegerType(runW);
      if (k == 2) {
        msbFirstParts.push_back(circt::sv::ConstantXOp::create(b_, loc, ty));
      } else if (k == 1) {
        msbFirstParts.push_back(circt::sv::ConstantZOp::create(b_, loc, ty));
      } else {
        llvm::APInt sliceAp = vAp.extractBits(runW, static_cast<unsigned>(lo));
        msbFirstParts.push_back(circt::hw::ConstantOp::create(b_, loc, sliceAp));
      }
      hi = lo - 1;
    }
    if (msbFirstParts.size() == 1)
      return msbFirstParts[0];
    return nsx::ConcatOp::create(b_, loc, b_.getIntegerType(spec.width),
                                 msbFirstParts);
  }

  mlir::Value emitExpr(const CoreExpr &e) {
    mlir::Location loc = toLoc(e.loc, e.reqIds);
    switch (e.kind) {
    case CoreExpr::Kind::Const: {
      ConstBitsSpec spec{e.width, e.hexVal,   e.zMaskHex,
                         e.hasZ,  e.xMaskHex, e.hasX};
      return emitConstBits(spec, loc);
    }
    case CoreExpr::Kind::Input:
    case CoreExpr::Kind::Wire:
    case CoreExpr::Kind::Reg:
      return env_.at(e.name);
    case CoreExpr::Kind::Resize: {
      mlir::Value arg = emitExpr(*e.args[0]);
      if (arg.getType() == b_.getIntegerType(e.width))
        return arg;
      return nsx::ResizeOp::create(b_, loc, b_.getIntegerType(e.width), arg,
                                   e.isSigned);
    }
    case CoreExpr::Kind::Slice: {
      mlir::Value arg = emitExpr(*e.args[0]);
      return nsx::SliceOp::create(
          b_, loc, b_.getIntegerType(e.width), arg,
          b_.getI32IntegerAttr(static_cast<int32_t>(e.msbIdx)),
          b_.getI32IntegerAttr(static_cast<int32_t>(e.lsbIdx)));
    }
    case CoreExpr::Kind::BitSelect: {
      mlir::Value base = emitExpr(*e.args[0]);
      mlir::Value idx = emitExpr(*e.args[1]);
      unsigned bw = e.args[0]->width;
      unsigned iw = e.args[1]->width;
      unsigned sw = std::max(bw, iw);
      mlir::Value bExt =
          (bw == sw)
              ? base
              : nsx::ResizeOp::create(b_, loc, b_.getIntegerType(sw), base,
                                      false)
                    .getResult();
      mlir::Value iExt =
          (iw == sw)
              ? idx
              : nsx::ResizeOp::create(b_, loc, b_.getIntegerType(sw), idx,
                                      false)
                    .getResult();
      mlir::Value shifted = nsx::ShrOp::create(b_, loc, bExt, iExt);
      if (sw == 1)
        return shifted;
      return nsx::ResizeOp::create(b_, loc, b_.getI1Type(), shifted, false);
    }
    case CoreExpr::Kind::Concat: {
      llvm::SmallVector<mlir::Value> args;
      for (const auto &a : e.args)
        args.push_back(emitExpr(*a));
      return nsx::ConcatOp::create(b_, loc, b_.getIntegerType(e.width), args);
    }
    case CoreExpr::Kind::Add:
      return nsx::AddOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::Sub:
      return nsx::SubOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::Mul:
      return nsx::MulOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::And:
      return nsx::AndOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::Or:
      return nsx::OrOp::create(b_, loc, emitExpr(*e.args[0]),
                               emitExpr(*e.args[1]));
    case CoreExpr::Kind::Xor:
      return nsx::XorOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::Not:
      return nsx::NotOp::create(b_, loc, emitExpr(*e.args[0]));
    case CoreExpr::Kind::Shl:
      return nsx::ShlOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::Shr:
      return nsx::ShrOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]));
    case CoreExpr::Kind::Cmp:
      return nsx::CmpOp::create(b_, loc, b_.getI1Type(),
                                b_.getStringAttr(e.opAttr),
                                emitExpr(*e.args[0]), emitExpr(*e.args[1]));
    case CoreExpr::Kind::Reduce:
      return nsx::ReduceOp::create(b_, loc, b_.getI1Type(),
                                   b_.getStringAttr(e.opAttr),
                                   emitExpr(*e.args[0]));
    case CoreExpr::Kind::Mux:
      return nsx::MuxOp::create(b_, loc, emitExpr(*e.args[0]),
                                emitExpr(*e.args[1]), emitExpr(*e.args[2]));
    case CoreExpr::Kind::MemRead: {
      mlir::Value addr = emitExpr(*e.args[0]);
      unsigned depth = memDepths_.at(e.name);
      unsigned addrIdxW = std::max(1U, llvm::Log2_32_Ceil(std::max(2U, depth)));
      if (e.args[0]->width < addrIdxW)
        addr = nsx::ResizeOp::create(b_, loc, b_.getIntegerType(addrIdxW), addr,
                                     false);
      mlir::Value slot = circt::sv::ArrayIndexInOutOp::create(
          b_, loc, memOps_.at(e.name), addr);
      return circt::sv::ReadInOutOp::create(b_, loc, slot);
    }
    case CoreExpr::Kind::Resolve: {
      auto wireOp =
          circt::sv::WireOp::create(b_, loc, b_.getIntegerType(e.width));
      for (const auto &a : e.args) {
        circt::sv::AssignOp::create(b_, loc, wireOp.getResult(), emitExpr(*a));
      }
      if (e.args.empty()) {
        mlir::Value zVal =
            circt::sv::ConstantZOp::create(b_, loc, b_.getIntegerType(e.width));
        circt::sv::AssignOp::create(b_, loc, wireOp.getResult(), zVal);
      }
      return circt::sv::ReadInOutOp::create(b_, loc, wireOp.getResult());
    }
    }
    return circt::hw::ConstantOp::create(b_, loc, b_.getIntegerType(e.width),
                                         0);
  }
};

} // namespace

mlir::OwningOpRef<mlir::ModuleOp>
generateNSXMLIR(mlir::MLIRContext &ctx, const CoreProgram &prog,
                std::vector<std::string> *codegenReqs) {
  ctx.loadDialect<nsx::NSXDialect, circt::hw::HWDialect,
                  circt::comb::CombDialect, circt::seq::SeqDialect,
                  circt::sv::SVDialect>();
  mlir::OpBuilder b(&ctx);
  auto top = mlir::ModuleOp::create(
      mlir::FileLineColLoc::get(b.getStringAttr("<nsx>"), 1, 1));
  std::set<std::string> emittedExterns;
  std::unordered_map<std::string, mlir::Operation *> externOps;
  for (const auto &mod : prog.modules) {
    b.setInsertionPointToEnd(top.getBody());
    ModuleMLIRBuilder mb(b, mod, codegenReqs);
    mb.emit(emittedExterns, externOps);
  }
  return top;
}

} // namespace nsx::codegen
