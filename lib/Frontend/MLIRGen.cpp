// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/MLIRGen.h"
#include "nsx/Dialect/NSX/NSXDialect.h"
#include "nsx/Dialect/NSX/NSXOps.h"

#include "circt/Dialect/Comb/CombDialect.h"
#include "circt/Dialect/Comb/CombOps.h"
#include "circt/Dialect/HW/HWAttributes.h"
#include "circt/Dialect/HW/HWDialect.h"
#include "circt/Dialect/HW/HWOps.h"
#include "circt/Dialect/HW/HWTypes.h"
#include "circt/Dialect/Seq/SeqDialect.h"
#include "circt/Dialect/SV/SVDialect.h"
#include "circt/Dialect/SV/SVOps.h"

#include "llvm/ADT/APInt.h"
#include "llvm/Support/MathExtras.h"
#include "mlir/IR/Builders.h"

#include <set>
#include <unordered_map>

namespace nsx::fe {

namespace {

class ModuleMLIRBuilder {
public:
  ModuleMLIRBuilder(mlir::OpBuilder &builder, const CoreModule &mod)
      : b_(builder), mod_(mod) {}

  void emit(mlir::ModuleOp top, std::set<std::string> &emittedExterns,
            std::unordered_map<std::string, mlir::Operation *> &externOps) {
    mlir::Location modLoc =
        mlir::FileLineColLoc::get(b_.getStringAttr(mod_.name), 1, 1);

    // Emit external module declarations referenced by this module
    for (const auto &ext : mod_.externalInstances) {
      if (emittedExterns.insert(ext.moduleName).second) {
        llvm::SmallVector<circt::hw::PortInfo> extPorts;
        for (const auto &ep : ext.ports) {
          circt::hw::PortInfo pi;
          pi.name = b_.getStringAttr(ep.name);
          if (ep.dir == CorePort::Dir::Inout) {
            pi.dir = circt::hw::ModulePort::Direction::Input;
            pi.type = circt::hw::InOutType::get(b_.getIntegerType(ep.width));
          } else {
            pi.dir = (ep.dir == CorePort::Dir::Input)
                         ? circt::hw::ModulePort::Direction::Input
                         : circt::hw::ModulePort::Direction::Output;
            pi.type = b_.getIntegerType(ep.width);
          }
          extPorts.push_back(pi);
        }
        llvm::SmallVector<mlir::Attribute> pDecls;
        for (const auto &p : ext.params) {
          mlir::Type pty =
              p.isString
                  ? mlir::Type(circt::hw::StringType::get(b_.getContext()))
                  : mlir::Type(b_.getI32Type());
          pDecls.push_back(circt::hw::ParamDeclAttr::get(
              b_.getContext(), b_.getStringAttr(p.name), pty,
              mlir::Attribute()));
        }
        auto extOp = circt::hw::HWModuleExternOp::create(
            b_, modLoc, b_.getStringAttr(ext.moduleName), extPorts,
            llvm::StringRef(), b_.getArrayAttr(pDecls));
        externOps[ext.moduleName] = extOp.getOperation();
      }
    }

    llvm::SmallVector<circt::hw::PortInfo> ports;
    for (const auto &p : mod_.ports) {
      circt::hw::PortInfo pi;
      pi.name = b_.getStringAttr(p.name);
      if (p.dir == CorePort::Dir::Inout) {
        pi.dir = circt::hw::ModulePort::Direction::Input;
        pi.type = circt::hw::InOutType::get(b_.getIntegerType(p.width));
      } else {
        pi.dir = (p.dir == CorePort::Dir::Input)
                     ? circt::hw::ModulePort::Direction::Input
                     : circt::hw::ModulePort::Direction::Output;
        pi.type = b_.getIntegerType(p.width);
      }
      ports.push_back(pi);
    }

    auto hwMod = circt::hw::HWModuleOp::create(
        b_, modLoc, b_.getStringAttr(mod_.name), ports);

    mlir::Block *body = hwMod.getBodyBlock();
    mlir::OpBuilder::InsertionGuard guard(b_);
    b_.setInsertionPointToStart(body);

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

    // Create registers with placeholder clk/reset/input/ce so combinational
    // expressions can reference registers and drive child clocks/resets.
    struct RegOps {
      nsx::RegOp regOp;
      mlir::Value dummyIn;
      mlir::Value dummyClk;
      mlir::Value dummyCe;
      mlir::Value dummyRst;
    };
    std::vector<RegOps> emittedRegs;

    // @req NSX-6.1-001
    // @req NSX-6.1-007
    // @req NSX-6.1-008
    // @req NSX-6.1-009
    // @req NSX-6.1-010
    // @req NSX-6.1-011
    // @req NSX-6.1-012
    // @req NSX-6.1-014
    // @req NSX-6.2-001
    // @req NSX-6.2-002
    // @req NSX-6.2-003
    // @req NSX-6.2-004
    // @req NSX-6.2-005
    // @req NSX-6.2-006
    // @req NSX-6.2-007
    // @req NSX-6.2-008
    // @req NSX-6.2-009
    for (const auto &r : mod_.registers) {
      mlir::Location rLoc = toLoc(r.loc, r.reqIds);
      auto ty = b_.getIntegerType(r.width);
      mlir::Value dummyIn = circt::hw::ConstantOp::create(b_, rLoc, ty, 0);
      mlir::Value dummyClk =
          circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
      mlir::Value dummyCe =
          circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
      mlir::Value dummyRst = {};
      mlir::Value initV = {};
      if (r.hasInit && r.hasReset) {
        dummyRst =
            circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
        initV = emitConstBits(r.width, r.initHexVal, r.initZMaskHex, r.initHasZ,
                              "0", false, rLoc);
      }
      auto regOp = nsx::RegOp::create(
          b_, rLoc, ty, dummyIn, dummyClk, dummyCe, dummyRst, initV,
          b_.getStringAttr(r.name),
          (r.hasInit && r.hasReset && mod_.config.resetMode == ResetMode::Async)
              ? b_.getUnitAttr()
              : nullptr,
          (!r.hasReset && r.powerOnZero) ? b_.getUnitAttr() : nullptr,
          b_.getBoolAttr(mod_.config.resetPolarity ==
                         ResetPolarity::ActiveHigh),
          b_.getBoolAttr(mod_.config.clockEdge == ClockEdge::Rising));
      env_[r.name] = regOp.getResult();
      emittedRegs.push_back({regOp, dummyIn, dummyClk, dummyCe, dummyRst});
    }

    // Create external module instances with dummy inputs
    struct ExtInstOps {
      circt::hw::InstanceOp instOp;
      std::vector<mlir::Value> dummyInputs;
      const CoreExternInstance *ext;
    };
    std::vector<ExtInstOps> emittedExtInsts;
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
        mlir::Type pty =
            p.isString
                ? mlir::Type(circt::hw::StringType::get(b_.getContext()))
                : mlir::Type(b_.getI32Type());
        mlir::Attribute pval =
            p.isString
                ? mlir::Attribute(b_.getStringAttr(p.strVal))
                : mlir::Attribute(b_.getI32IntegerAttr(static_cast<int32_t>(p.intVal)));
        pArgs.push_back(circt::hw::ParamDeclAttr::get(
            b_.getContext(), b_.getStringAttr(p.name), pty, pval));
      }
      auto instOp = circt::hw::InstanceOp::create(
          b_, eLoc, extModOp, b_.getStringAttr(ext.instName), dInputs,
          b_.getArrayAttr(pArgs));
      size_t resIdx = 0;
      for (const auto &ow : ext.outputWires) {
        if (resIdx < instOp.getNumResults())
          env_[ow.second] = instOp.getResult(resIdx++);
      }
      emittedExtInsts.push_back({instOp, std::move(dummyVec), &ext});
    }

    // Create unpacked array memories (before wires so async MemRead can read them)
    for (const auto &m : mod_.memories) {
      mlir::Location mLoc = toLoc(m.loc, m.reqIds);
      auto elemTy = b_.getIntegerType(m.width);
      auto arrTy = circt::hw::UnpackedArrayType::get(elemTy, m.depth);
      auto memOp =
          circt::sv::RegOp::create(b_, mLoc, arrTy, b_.getStringAttr(m.name));
      memOps_[m.name] = memOp;
      memDepths_[m.name] = m.depth;

      if (m.hasInit) {
        unsigned addrIdxW =
            std::max(1U, llvm::Log2_32_Ceil(std::max(2U, m.depth)));
        circt::sv::InitialOp::create(b_, mLoc, [&]() {
          for (unsigned k = 0; k < m.depth; ++k) {
            mlir::Value idxConst = circt::hw::ConstantOp::create(
                b_, mLoc, llvm::APInt(addrIdxW, k));
            mlir::Value valConst = emitConstBits(
                m.width, m.initHexVals[k], m.initZMaskHexVals[k],
                m.initHasZVals[k], "0", false, mLoc);
            mlir::Value slot = circt::sv::ArrayIndexInOutOp::create(
                b_, mLoc, memOp, idxConst);
            circt::sv::BPAssignOp::create(b_, mLoc, slot, valConst);
          }
        });
      }
    }

    // Lower topologically ordered wires (and top-level inout ports)
    // @req NSX-5.3-035
    // @req NSX-5.3-036
    for (const auto &w : mod_.wires) {
      mlir::Location wLoc = toLoc(w.loc, w.reqIds);
      const std::string resolvedSuffix = "__resolved";
      if (w.name.size() > resolvedSuffix.size() &&
          w.name.compare(w.name.size() - resolvedSuffix.size(),
                         resolvedSuffix.size(), resolvedSuffix) == 0) {
        std::string ioName =
            w.name.substr(0, w.name.size() - resolvedSuffix.size());
        auto ioIt = inoutMap_.find(ioName);
        if (inoutArgs_.count(ioName)) {
          mlir::Value ioArg = inoutArgs_.at(ioName);
          if (ioIt != inoutMap_.end()) {
            for (const auto &d : ioIt->second->drives) {
              circt::sv::AssignOp::create(b_, wLoc, ioArg, emitExpr(*d.value));
            }
          }
          env_[w.name] = circt::sv::ReadInOutOp::create(b_, wLoc, ioArg);
          continue;
        }
      }
      env_[w.name] = emitGuardedList(w.drives, w.width, wLoc);
    }

    // Patch register next-data, clock, reset, and clock-enable expressions
    struct RegConflictWarn {
      mlir::Value clk;
      mlir::Value cond;
      mlir::Location loc;
      bool isFsmState;
      std::string label;
    };
    std::vector<RegConflictWarn> emittedRegWarnings;
    for (size_t i = 0; i < mod_.registers.size(); ++i) {
      const auto &r = mod_.registers[i];
      auto &ro = emittedRegs[i];
      mlir::Location rLoc = ro.regOp.getLoc();
      auto ty = b_.getIntegerType(r.width);

      std::string rClkName =
          r.clockSignal.empty() ? mod_.config.clockName : r.clockSignal;
      mlir::Value actualClk =
          env_.count(rClkName)
              ? env_.at(rClkName)
              : circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0)
                    .getResult();
      ro.regOp.getClkMutable().set(actualClk);
      ro.dummyClk.getDefiningOp()->erase();

      std::string rRstName =
          r.resetSignal.empty() ? mod_.config.resetName : r.resetSignal;
      if (ro.dummyRst) {
        mlir::Value actualRst =
            env_.count(rRstName)
                ? env_.at(rRstName)
                : circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0)
                      .getResult();
        ro.regOp.getResetMutable().assign(actualRst);
        ro.dummyRst.getDefiningOp()->erase();
      }

      mlir::Value ce = {};
      mlir::Value data = {};
      if (r.writes.empty()) {
        ce = circt::hw::ConstantOp::create(b_, rLoc, b_.getI1Type(), 0);
        data = circt::hw::ConstantOp::create(b_, rLoc, ty, 0);
      } else if (r.writes.size() == 1) {
        ce = emitExpr(*r.writes[0].guard);
        data = emitExpr(*r.writes[0].value);
      } else {
        std::vector<mlir::Value> guards, vals;
        guards.reserve(r.writes.size());
        vals.reserve(r.writes.size());
        for (size_t k = 0; k < r.writes.size(); ++k) {
          guards.push_back(emitExpr(*r.writes[k].guard));
          vals.push_back(emitExpr(*r.writes[k].value));
        }
        for (size_t k = r.writes.size(); k-- > 0;) {
          if (!ce) {
            ce = guards[k];
            data = vals[k];
          } else {
            ce = nsx::OrOp::create(b_, rLoc, guards[k], ce);
            data = nsx::MuxOp::create(b_, rLoc, guards[k], vals[k], data);
          }
        }
        mlir::Value conflictCond = {};
        for (size_t ii = 0; ii < guards.size(); ++ii) {
          for (size_t jj = ii + 1; jj < guards.size(); ++jj) {
            mlir::Value pair =
                nsx::AndOp::create(b_, rLoc, guards[ii], guards[jj]);
            conflictCond =
                conflictCond
                    ? nsx::OrOp::create(b_, rLoc, conflictCond, pair)
                          .getResult()
                    : pair;
          }
        }
        if (conflictCond) {
          mlir::Value xConst = circt::sv::ConstantXOp::create(b_, rLoc, ty);
          data = nsx::MuxOp::create(b_, rLoc, conflictCond, xConst, data);
          if (mod_.config.target == CompileTarget::Sim) {
            mlir::Value warnCond = conflictCond;
            if (r.hasReset && env_.count(rRstName) > 0) {
              mlir::Value rRstVal = env_.at(rRstName);
              mlir::Value notReset =
                  (mod_.config.resetPolarity == ResetPolarity::ActiveHigh)
                      ? nsx::NotOp::create(b_, rLoc, rRstVal).getResult()
                      : rRstVal;
              warnCond = nsx::AndOp::create(b_, rLoc, warnCond, notReset);
            }
            std::string label = r.displayName.empty() ? r.name : r.displayName;
            emittedRegWarnings.push_back(
                {actualClk, warnCond, rLoc, r.isFsmState, std::move(label)});
          }
        }
      }
      ro.regOp.getInputMutable().set(data);
      ro.regOp.getCeMutable().set(ce);
      ro.dummyIn.getDefiningOp()->erase();
      ro.dummyCe.getDefiningOp()->erase();
    }

    auto modEdge = (mod_.config.clockEdge == ClockEdge::Rising)
                       ? circt::sv::EventControl::AtPosEdge
                       : circt::sv::EventControl::AtNegEdge;
    if (mod_.config.target == CompileTarget::Sim &&
        !emittedRegWarnings.empty()) {
      // @req NSX-3.2-018
      // @req NSX-4.3-015
      // @req NSX-5.3-021
      for (const auto &rw : emittedRegWarnings) {
        std::string msg =
            rw.isFsmState
                ? ("NSX runtime warning [NSX-4.3-015]: simultaneous transitions to distinct states in FSM '" +
                   rw.label + "'")
                : ("NSX runtime warning [NSX-3.2-018]: simultaneous writes to register '" +
                   rw.label + "'");
        circt::sv::AlwaysFFOp::create(b_, rw.loc, modEdge, rw.clk, [&]() {
          circt::sv::IfOp::create(b_, rw.loc, rw.cond, [&]() {
            circt::sv::WarningProceduralOp::create(b_, rw.loc,
                                                   b_.getStringAttr(msg));
          });
        });
      }
    }

    // Patch external instance inputs
    for (auto &ei : emittedExtInsts) {
      size_t inIdxPort = 0;
      for (const auto &ep : ei.ext->ports) {
        if (ep.dir == CorePort::Dir::Input) {
          mlir::Value val = circt::hw::ConstantOp::create(
              b_, ei.instOp.getLoc(), b_.getIntegerType(ep.width), 0);
          for (const auto &idrv : ei.ext->inputDrives) {
            if (idrv.first == ep.name && !idrv.second.empty()) {
              val = emitGuardedList(idrv.second, ep.width, ei.instOp.getLoc());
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

    // Emit synchronous memory writes inside sv.alwaysff
    for (const auto &m : mod_.memories) {
      if (m.writes.empty())
        continue;
      mlir::Location mLoc = toLoc(m.loc, m.reqIds);
      auto memOp = memOps_.at(m.name);
      unsigned addrIdxW =
          std::max(1U, llvm::Log2_32_Ceil(std::max(2U, m.depth)));
      std::string mClkName =
          m.clockSignal.empty() ? mod_.config.clockName : m.clockSignal;
      mlir::Value mClkVal =
          env_.count(mClkName)
              ? env_.at(mClkName)
              : circt::hw::ConstantOp::create(b_, mLoc, b_.getI1Type(), 0)
                    .getResult();
      std::string mRstName =
          m.resetSignal.empty() ? mod_.config.resetName : m.resetSignal;
      mlir::Value notReset = {};
      if (m.hasReset && env_.count(mRstName) > 0) {
        mlir::Value mRstVal = env_.at(mRstName);
        if (mod_.config.resetPolarity == ResetPolarity::ActiveHigh)
          notReset = nsx::NotOp::create(b_, mLoc, mRstVal);
        else
          notReset = mRstVal;
      }
      struct EmittedMemWr {
        mlir::Value en, addr, data, origAddr;
        unsigned origAddrW;
        mlir::Location loc;
      };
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
        emWrites.push_back({g, a, d, origA, wr.addr->width, wLoc});
      }
      mlir::Value memHazardCond = {};
      if (mod_.config.target == CompileTarget::Sim && emWrites.size() >= 2) {
        // @req NSX-5.3-032
        // @req NSX-5.3-033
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
            mlir::Value depthConst = circt::hw::ConstantOp::create(
                b_, mLoc, llvm::APInt(cmpW, m.depth));
            mlir::Value inBounds = nsx::CmpOp::create(
                b_, mLoc, b_.getI1Type(), b_.getStringAttr("ult"), extAi,
                depthConst);
            mlir::Value sameAddr = nsx::CmpOp::create(
                b_, mLoc, b_.getI1Type(), b_.getStringAttr("eq"), extAi, extAj);
            mlir::Value bothEn =
                nsx::AndOp::create(b_, mLoc, emWrites[ii].en, emWrites[jj].en);
            mlir::Value addrMatch =
                nsx::AndOp::create(b_, mLoc, sameAddr, inBounds);
            mlir::Value pairHaz =
                nsx::AndOp::create(b_, mLoc, bothEn, addrMatch);
            memHazardCond =
                memHazardCond
                    ? nsx::OrOp::create(b_, mLoc, memHazardCond, pairHaz)
                          .getResult()
                    : pairHaz;
          }
        }
      }
      circt::sv::AlwaysFFOp::create(b_, mLoc, modEdge, mClkVal, [&]() {
        if (memHazardCond) {
          circt::sv::IfOp::create(b_, mLoc, memHazardCond, [&]() {
            circt::sv::ErrorProceduralOp::create(
                b_, mLoc,
                b_.getStringAttr(
                    "NSX runtime error [NSX-5.3-032]: memory write hazard on '" +
                    m.name + "'"));
            circt::sv::FatalProceduralOp::create(b_, mLoc, 1);
          });
        }
        for (const auto &ew : emWrites) {
          circt::sv::IfOp::create(b_, ew.loc, ew.en, [&]() {
            mlir::Value slot = circt::sv::ArrayIndexInOutOp::create(
                b_, ew.loc, memOp, ew.addr);
            circt::sv::PAssignOp::create(b_, ew.loc, slot, ew.data);
          });
        }
      });
    }

    // Emit simulation tasks ($display/$write/$monitor/$finish/$stop) for --target sim
    if (mod_.config.target == CompileTarget::Sim && !mod_.simTasks.empty()) {
      // @req NSX-6.3-002
      // @req NSX-6.3-005
      // @req NSX-6.3-006
      // @req NSX-6.3-007
      // @req NSX-6.3-008
      // @req NSX-6.3-009
      // @req NSX-6.3-011
      // @req NSX-6.3-035
      // @req NSX-6.3-037
      if (mlir::Value simClk = resolveModuleClock()) {
        struct EmittedSimTask {
          const CoreSimTask *task;
          mlir::Value guard;
          llvm::SmallVector<mlir::Value> args;
          mlir::Location loc;
        };
        std::vector<EmittedSimTask> emTasks;
        emTasks.reserve(mod_.simTasks.size());
        for (const auto &st : mod_.simTasks) {
          mlir::Location tLoc = toLoc(st.loc, st.reqIds);
          mlir::Value tGuard = emitExpr(*st.guard);
          llvm::SmallVector<mlir::Value> tArgs;
          tArgs.reserve(st.args.size());
          for (const auto &arg : st.args)
            tArgs.push_back(emitExpr(*arg));
          emTasks.push_back({&st, tGuard, std::move(tArgs), tLoc});
        }
        circt::sv::AlwaysFFOp::create(b_, modLoc, modEdge, simClk, [&]() {
          for (const auto &et : emTasks) {
            const auto &st = *et.task;
            circt::sv::IfOp::create(b_, et.loc, et.guard, [&]() {
              auto emitFormatCall = [&](llvm::StringRef svName) {
                std::string fmt = "$" + svName.str() + "(";
                if (st.hasFormat) {
                  fmt += "\"" + escapeVerbatimSVString(st.formatStr) + "\"";
                  for (size_t ai = 0; ai < et.args.size(); ++ai)
                    fmt += ", {{" + std::to_string(ai) + "}}";
                }
                fmt += ");";
                circt::sv::VerbatimOp::create(b_, et.loc,
                                              b_.getStringAttr(fmt), et.args);
              };
              if (st.kind == "display") {
                emitFormatCall("display");
              } else if (st.kind == "write") {
                emitFormatCall("write");
              } else if (st.kind == "monitor") {
                emitFormatCall("monitor");
              } else if (st.kind == "finish") {
                if (st.hasFormat)
                  emitFormatCall("display");
                circt::sv::FinishOp::create(b_, et.loc, 1);
              } else if (st.kind == "stop") {
                if (st.hasFormat)
                  emitFormatCall("display");
                circt::sv::StopOp::create(b_, et.loc, 1);
              }
            });
          }
        });
      }
    }

    // Lower outputs and update hw.output
    llvm::SmallVector<mlir::Value> outVals;
    for (const auto &o : mod_.outputs) {
      mlir::Location oLoc = toLoc(o.loc, o.reqIds);
      mlir::Value ov = emitGuardedList(o.drives, o.width, oLoc);
      env_[o.name] = ov;
      outVals.push_back(ov);
    }
    auto *term = body->getTerminator();
    term->setOperands(outVals);
  }

private:
  mlir::OpBuilder &b_;
  const CoreModule &mod_;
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

  mlir::Value emitConstBits(unsigned width, const std::string &hexVal,
                            const std::string &zMaskHex, bool hasZ,
                            const std::string &xMaskHex, bool hasX,
                            mlir::Location loc) {
    llvm::APInt vAp(width, hexVal.empty() ? "0" : hexVal, 16);
    if (!hasZ && !hasX) {
      return circt::hw::ConstantOp::create(b_, loc, vAp);
    }
    llvm::APInt zAp(width, (hasZ && !zMaskHex.empty()) ? zMaskHex : "0", 16);
    llvm::APInt xAp(width, (hasX && !xMaskHex.empty()) ? xMaskHex : "0", 16);
    auto bitKind = [&](unsigned idx) -> int {
      if (xAp[idx])
        return 2;
      if (zAp[idx])
        return 1;
      return 0;
    };
    llvm::SmallVector<mlir::Value> msbFirstParts;
    int hi = static_cast<int>(width) - 1;
    while (hi >= 0) {
      int k = bitKind(static_cast<unsigned>(hi));
      int lo = hi;
      while (lo > 0 && bitKind(static_cast<unsigned>(lo - 1)) == k)
        --lo;
      unsigned runW = static_cast<unsigned>(hi - lo + 1);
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
    return nsx::ConcatOp::create(b_, loc, b_.getIntegerType(width), msbFirstParts);
  }

  mlir::Value emitExpr(const CoreExpr &e) {
    mlir::Location loc = toLoc(e.loc, e.reqIds);
    switch (e.kind) {
    case CoreExpr::Kind::Const: {
      return emitConstBits(e.width, e.hexVal, e.zMaskHex, e.hasZ,
                           e.xMaskHex, e.hasX, loc);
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

mlir::OwningOpRef<mlir::ModuleOp> generateNSXMLIR(mlir::MLIRContext &ctx,
                                                  const CoreProgram &prog) {
  ctx.loadDialect<nsx::NSXDialect, circt::hw::HWDialect,
                  circt::comb::CombDialect, circt::seq::SeqDialect,
                  circt::sv::SVDialect>();
  mlir::OpBuilder b(&ctx);
  auto top = mlir::ModuleOp::create(b.getUnknownLoc());
  std::set<std::string> emittedExterns;
  std::unordered_map<std::string, mlir::Operation *> externOps;
  for (const auto &mod : prog.modules) {
    b.setInsertionPointToEnd(top.getBody());
    ModuleMLIRBuilder mb(b, mod);
    mb.emit(top, emittedExterns, externOps);
  }
  return top;
}

} // namespace nsx::fe
