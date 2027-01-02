// SPDX-License-Identifier: Apache-2.0
#include "LoweringInternal.h"

#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::lowering_detail {

namespace {

bool isUnderscoreSvReserved(const std::string &s) {
  static const std::unordered_set<std::string> kSvUnderscoreWords = {
      "accept_on",      "always_comb",    "always_ff",    "always_latch",
      "first_match",    "ignore_bins",    "illegal_bins", "join_any",
      "join_none",      "reject_on",      "s_always",     "s_eventually",
      "s_nexttime",     "s_until",        "s_until_with", "sync_accept_on",
      "sync_reject_on", "wait_order",
  };
  return kSvUnderscoreWords.count(s) > 0;
}

std::string sanitizeSingleUnderscoreJoin(const std::string &a,
                                         const std::string &b) {
  std::string raw = a;
  if (!b.empty()) {
    if (!raw.empty() && raw.back() != '_' && b.front() != '_')
      raw.push_back('_');
    raw.append(b);
  }
  std::string clean;
  clean.reserve(raw.size() + 2U);
  for (char c : raw) {
    bool okChar =
        (std::isalnum(static_cast<unsigned char>(c)) != 0) || c == '_';
    if (!okChar)
      continue;
    if (c == '_' && (clean.empty() || clean.back() == '_'))
      continue;
    clean.push_back(c);
  }
  while (!clean.empty() && clean.back() == '_')
    clean.pop_back();
  if (clean.empty() || std::isalpha(static_cast<unsigned char>(clean[0])) == 0)
    clean = clean.empty() ? std::string("nsx") : ("nsx_" + clean);
  return clean;
}

struct AccessStep {
  bool isMember = false;
  std::string memberName;
  const ExprAST *indexExpr = nullptr;
  const ExprAST *sliceLoExpr = nullptr;
  SourceLoc loc;
};

bool collectPostfixChain(const ExprAST *e, const ExprAST *&rootOut,
                           std::vector<AccessStep> &stepsOut) {
  std::vector<AccessStep> rev;
  const ExprAST *cur = e;
  while (cur) {
    if (cur->kind == ExprAST::Kind::MemberAccess && !cur->children.empty()) {
      rev.push_back(
          AccessStep{true, cur->name, nullptr, nullptr, cur->loc});
      cur = cur->children[0].get();
    } else if (cur->kind == ExprAST::Kind::BitSelect &&
               cur->children.size() == 2) {
      rev.push_back(AccessStep{false, "", cur->children[1].get(), nullptr,
                                 cur->loc});
      cur = cur->children[0].get();
    } else if (cur->kind == ExprAST::Kind::Slice && cur->children.size() == 3) {
      rev.push_back(AccessStep{false, "", cur->children[1].get(),
                                 cur->children[2].get(), cur->loc});
      cur = cur->children[0].get();
    } else {
      break;
    }
  }
  rootOut = cur;
  stepsOut.assign(rev.rbegin(), rev.rend());
  return !stepsOut.empty();
}

const StructFieldInfo *findStructField(const StructInfo &si,
                                           const std::string &fname) {
  for (const auto &f : si.fields) {
    if (f.name == fname)
      return &f;
  }
  return nullptr;
}

std::unique_ptr<ExprAST> makeMemberRefExpr(const std::string &varName,
                                             const std::string &leafName,
                                             const SourceLoc &loc) {
  auto ma = std::make_unique<ExprAST>();
  ma->kind = ExprAST::Kind::MemberAccess;
  ma->loc = loc;
  ma->name = leafName;
  ma->children.push_back(FrontendLowerer::makeIdentExpr(varName, loc));
  return ma;
}

std::unique_ptr<ExprAST> makeEqConstCond(const std::string &idxWire,
                                           unsigned idxWidth, uint64_t val,
                                           const SourceLoc &loc) {
  auto eq = std::make_unique<ExprAST>();
  eq->kind = ExprAST::Kind::Binary;
  eq->binaryOp = BinaryOpKind::Eq;
  eq->loc = loc;
  eq->children.push_back(FrontendLowerer::makeIdentExpr(idxWire, loc));
  eq->children.push_back(
      FrontendLowerer::makeBitsLitExpr(idxWidth, FeAPInt(idxWidth, val), loc));
  return eq;
}

bool indexFitsInWidth(uint64_t k, unsigned idxWidth) {
  if (idxWidth == 0 || idxWidth >= 63U)
    return true;
  return k < (uint64_t{1} << idxWidth);
}

std::unique_ptr<ExprAST> wrapWidthCast(std::unique_ptr<ExprAST> inner,
                                         unsigned width, const SourceLoc &loc) {
  auto wc = std::make_unique<ExprAST>();
  wc->kind = ExprAST::Kind::WidthCast;
  wc->loc = loc;
  wc->castWidth = width;
  wc->children.push_back(std::move(inner));
  return wc;
}

void wrapPreAndCoreIntoOut(const SourceLoc &loc, ModuleLoweringEnv &env,
                             std::vector<std::unique_ptr<StmtAST>> &preBefore,
                             std::vector<std::unique_ptr<StmtAST>> &core,
                             std::vector<std::unique_ptr<StmtAST>> &out) {
  std::vector<std::unique_ptr<StmtAST>> localPre;
  std::swap(localPre, env.pendingPreStmts);
  std::swap(preBefore, env.pendingPreStmts);
  if (localPre.empty() && core.size() == 1) {
    out.push_back(std::move(core[0]));
    return;
  }
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = loc;
  for (auto &p : localPre)
    blk->stmts.push_back(std::move(p));
  for (auto &c : core)
    blk->stmts.push_back(std::move(c));
  if (!blk->stmts.empty())
    out.push_back(std::move(blk));
}

struct DynamicIdxWire {
  std::string wireName;
  unsigned width = 0;
  SourceLoc loc;
};

bool prepareDynamicIndexWire(FrontendLowerer &low, ModuleLoweringEnv &env,
                               const ExprAST *idxExpr, const SourceLoc &loc,
                               const char *reqTag, DynamicIdxWire &outIdx) {
  auto lowIdx = low.lowerExpr(idxExpr, env);
  if (lowIdx.type.kind == SigType::Kind::Enum ||
      lowIdx.type.kind == SigType::Kind::Struct) {
    low.diag().error("E4031", "sema", loc,
                     "array index must be an integer or bit-vector expression",
                     reqTag);
    return false;
  }
  outIdx.width = (lowIdx.type.width > 0) ? lowIdx.type.width : 32U;
  outIdx.loc = loc;
  if (lowIdx.type.width == 0)
    lowIdx.expr = wrapWidthCast(std::move(lowIdx.expr), outIdx.width, loc);
  outIdx.wireName = low.bindExprToHelperWire(env, std::move(lowIdx.expr),
                                             outIdx.width, loc, "nsx_ai");
  return true;
}

void appendGuardedWriteBranch(StmtAST &anySt, const DynamicIdxWire &idx,
                                unsigned k, const SourceLoc &blkLoc,
                                std::vector<std::unique_ptr<StmtAST>> &brStmts) {
  if (brStmts.empty())
    return;
  GuardedBranchAST gb;
  gb.loc = idx.loc;
  gb.cond = makeEqConstCond(idx.wireName, idx.width, k, idx.loc);
  if (brStmts.size() == 1) {
    gb.body = std::move(brStmts[0]);
  } else {
    auto blk = std::make_unique<StmtAST>();
    blk->kind = StmtAST::Kind::Block;
    blk->loc = blkLoc;
    blk->stmts = std::move(brStmts);
    gb.body = std::move(blk);
  }
  anySt.branches.push_back(std::move(gb));
}

} // namespace

// @req NSX-8.5-001
std::string mangleNslIdent(const std::string &base, const std::string &suffix,
                             std::unordered_set<std::string> *used) {
  std::string stem = sanitizeSingleUnderscoreJoin(base, suffix);
  auto isBlocked = [&](const std::string &cand) {
    return isNslReservedWord40(cand) || isUnderscoreSvReserved(cand) ||
           (used != nullptr && used->count(cand) > 0);
  };
  std::string cand = stem;
  unsigned n = 0;
  while (isBlocked(cand)) {
    cand = sanitizeSingleUnderscoreJoin(stem, "n" + std::to_string(n++));
  }
  if (used != nullptr)
    used->insert(cand);
  return cand;
}

std::unique_ptr<ExprAST>
FrontendLowerer::makeSliceOrBitExpr(std::unique_ptr<ExprAST> base,
                                     unsigned msb, unsigned lsb,
                                     const SourceLoc &loc) {
  if (msb == lsb) {
    auto bs = std::make_unique<ExprAST>();
    bs->kind = ExprAST::Kind::BitSelect;
    bs->loc = loc;
    bs->idx1Loc = loc;
    bs->children.push_back(std::move(base));
    bs->children.push_back(makeUIntLitExpr(lsb, loc));
    return bs;
  }
  auto sl = std::make_unique<ExprAST>();
  sl->kind = ExprAST::Kind::Slice;
  sl->loc = loc;
  sl->idx1Loc = loc;
  sl->idx2Loc = loc;
  sl->children.push_back(std::move(base));
  sl->children.push_back(makeUIntLitExpr(msb, loc));
  sl->children.push_back(makeUIntLitExpr(lsb, loc));
  return sl;
}

std::string FrontendLowerer::bindExprToHelperWire(
    ModuleLoweringEnv &env, std::unique_ptr<ExprAST> expr, unsigned width,
    const SourceLoc &loc, const char *stem) {
  if (expr && expr->kind == ExprAST::Kind::Ident)
    return expr->name;
  std::string wName = allocateHelperWire(env, stem, std::max(1U, width), loc);
  env.pendingPreStmts.push_back(makeSimpleAssignStmt(
      makeIdentExpr(wName, loc), wName, std::move(expr), /*isSync=*/false,
      loc));
  return wName;
}

bool FrontendLowerer::resolveNamedValueType(const std::string &typeName,
                                               const SourceLoc &loc,
                                               SigType &outType,
                                               const char *reqTag) {
  auto eit = enums_.find(typeName);
  if (eit != enums_.end()) {
    addReq("NSX-8.3-005");
    outType = SigType{SigType::Kind::Enum, eit->second.width, typeName};
    return true;
  }
  auto sit = structs_.find(typeName);
  if (sit != structs_.end()) {
    addReq(reqTag);
    outType =
        SigType{SigType::Kind::Struct, sit->second.totalWidth, typeName};
    return true;
  }
  addReq(reqTag);
  diag_.error("E4021", "sema", loc, "unknown type '" + typeName + "'", reqTag);
  return false;
}

bool FrontendLowerer::resolveTypeSpec(
    const TypeSpecAST &ts,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    SigType &outType, const ModuleLoweringEnv *modEnv) {
  if (ts.isInteger) {
    outType = SigType{SigType::Kind::UnsizedInt, 0, ""};
    return true;
  }
  if (ts.isBracketBits) {
    FeAPInt wv(256, 0);
    if (!evalConstIntVal(ts.widthExpr.get(), constEnv, wv, modEnv) ||
        wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
      diag_.error("E4011", "sema", ts.loc,
                  "type bitwidth must be a positive compile-time integer");
      return false;
    }
    outType = SigType{SigType::Kind::Bits,
                        static_cast<unsigned>(wv.getZExtValue()), ""};
    return true;
  }
  return resolveNamedValueType(ts.typeName, ts.loc, outType, "NSX-8.6-002");
}

void FrontendLowerer::finalizeStructLayout(StructInfo &sInfo) {
  unsigned curFieldMsb = sInfo.totalWidth;
  for (auto &f : sInfo.fields) {
    if (curFieldMsb >= f.width && f.width > 0) {
      f.msb = curFieldMsb - 1U;
      f.lsb = curFieldMsb - f.width;
      curFieldMsb -= f.width;
    }
  }
  unsigned curLeafMsb = sInfo.totalWidth;
  for (auto &lf : sInfo.leaves) {
    if (curLeafMsb >= lf.width && lf.width > 0) {
      lf.msb = curLeafMsb - 1U;
      lf.lsb = curLeafMsb - lf.width;
      curLeafMsb -= lf.width;
    }
  }
}

namespace {

void emitFlattenedLeafMember(
    const std::unordered_map<std::string, StructInfo> &structs,
    const StructMemberAST &m, const SigType &elemType,
    const std::string &prefix, std::unordered_set<std::string> &usedLeafNames,
    StructDefAST &outSd) {
  if (elemType.kind == SigType::Kind::Struct) {
    const auto &subInfo = structs.at(elemType.typeName);
    for (const auto &subLf : subInfo.leaves) {
      std::string flat =
          mangleNslIdent(prefix, subLf.flatName, &usedLeafNames);
      StructMemberAST om;
      om.name = flat;
      om.loc = m.loc;
      om.widthLoc = m.loc;
      if (subLf.width != 1U)
        om.widthExpr = FrontendLowerer::makeUIntLitExpr(subLf.width, m.loc);
      outSd.members.push_back(std::move(om));
    }
    return;
  }
  std::string flat = mangleNslIdent(prefix, "", &usedLeafNames);
  StructMemberAST om;
  om.name = flat;
  om.loc = m.loc;
  om.widthLoc = m.widthLoc.file.empty() ? m.loc : m.widthLoc;
  if (elemType.width != 1U)
    om.widthExpr = FrontendLowerer::makeUIntLitExpr(elemType.width, om.widthLoc);
  outSd.members.push_back(std::move(om));
}

bool constFieldMatchesExpectedType(const StructFieldInfo &f,
                                     const ConstValue &fv) {
  if (fv.isReal)
    return false;
  SigType expT = (f.arrayCount == 0)
                       ? f.elemType
                       : SigType{SigType::Kind::Bits, f.width, ""};
  if (expT.kind == SigType::Kind::Enum)
    return fv.enumType == expT.typeName;
  if (expT.kind == SigType::Kind::Struct)
    return fv.structType == expT.typeName;
  if (!fv.enumType.empty() || !fv.structType.empty())
    return false;
  if (fv.isSized)
    return fv.width == f.width;
  return !fv.intVal.isNegative() && fv.intVal.getActiveBits() <= f.width;
}

OptVal<uint64_t> lookupIdentWidthOf(
    const std::string &name,
    const std::unordered_map<std::string, EnumInfo> &enums,
    const std::unordered_map<std::string, StructInfo> &structs,
    const ModuleLoweringEnv *modEnv) {
  if (auto eit = enums.find(name); eit != enums.end())
    return static_cast<uint64_t>(eit->second.width);
  if (auto sit = structs.find(name); sit != structs.end())
    return static_cast<uint64_t>(sit->second.totalWidth);
  if (modEnv == nullptr)
    return {};
  if (auto sigIt = modEnv->sigs.find(name);
      sigIt != modEnv->sigs.end() && sigIt->second.width > 0) {
    return static_cast<uint64_t>(sigIt->second.width);
  }
  if (auto arrIt = modEnv->arrays.find(name);
      arrIt != modEnv->arrays.end() && arrIt->second.elemType.width > 0) {
    return static_cast<uint64_t>(arrIt->second.elemType.width) *
           arrIt->second.count;
  }
  return {};
}

} // namespace

// @req NSX-8.6-001
// @req NSX-8.7-001
void FrontendLowerer::appendFlattenedStructMember(
    const StructMemberAST &m,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
    StructInfo &sInfo) {
  if (findStructField(sInfo, m.name) != nullptr) {
    diag_.error("E4020", "sema", m.loc,
                "duplicate member '" + m.name + "' in struct '" + sInfo.name +
                    "'");
    return;
  }
  SigType elemType{SigType::Kind::Bits, 1U, ""};
  if (!m.typeName.empty()) {
    if (m.typeName == sInfo.name) {
      addReq("NSX-8.6-001");
      diag_.error("E4021", "sema", m.typeLoc,
                  "recursive struct member type '" + m.typeName + "'",
                  "NSX-8.6-001");
      return;
    }
    if (!resolveNamedValueType(m.typeName, m.typeLoc, elemType,
                                 "NSX-8.6-001")) {
      return;
    }
  } else if (m.widthExpr) {
    FeAPInt wv(256, 0);
    if (!evalConstIntVal(m.widthExpr.get(), constEnv, wv) || wv.isNegative() ||
        wv.isZero() || wv.getActiveBits() > 16U) {
      diag_.error("E4011", "sema", m.widthLoc,
                  "struct member bitwidth must be a positive compile-time "
                  "integer");
      return;
    }
    elemType.width = static_cast<unsigned>(wv.getZExtValue());
  }

  unsigned arrCount = 0;
  if (m.arrayCountExpr) {
    addReq("NSX-8.7-001");
    FeAPInt cv(256, 0);
    if (!evalConstIntVal(m.arrayCountExpr.get(), constEnv, cv) ||
        cv.isNegative() || cv.isZero() || cv.ugt(FeAPInt(256, 4096))) {
      diag_.error("E4011", "sema", m.arrayCountLoc,
                  "struct member array count must be a positive compile-time "
                  "integer",
                  "NSX-8.7-001");
      return;
    }
    arrCount = static_cast<unsigned>(cv.getZExtValue());
  }

  unsigned copies = (arrCount == 0) ? 1U : arrCount;
  size_t leafStart = sInfo.leaves.size();
  size_t outStart = outSd.members.size();
  if (arrCount == 0) {
    emitFlattenedLeafMember(structs_, m, elemType, m.name, usedLeafNames,
                              outSd);
  } else {
    for (unsigned k = 0; k < copies; ++k) {
      emitFlattenedLeafMember(
          structs_, m, elemType,
          mangleNslIdent(m.name, std::to_string(k), nullptr), usedLeafNames,
          outSd);
    }
  }
  for (size_t idx = outStart; idx < outSd.members.size(); ++idx) {
    const auto &om = outSd.members[idx];
    unsigned lw = om.widthExpr ? static_cast<unsigned>(
                                     std::stoul(om.widthExpr->uintText))
                               : 1U;
    sInfo.leaves.push_back(StructLeafInfo{om.name, lw, 0, 0});
  }

  StructFieldInfo fi;
  fi.name = m.name;
  fi.elemType = elemType;
  fi.arrayCount = arrCount;
  fi.width = elemType.width * copies;
  fi.enumType =
      (elemType.kind == SigType::Kind::Enum) ? elemType.typeName : "";
  fi.leafOffset = leafStart;
  fi.leafCount = sInfo.leaves.size() - leafStart;
  sInfo.totalWidth += fi.width;
  sInfo.fields.push_back(std::move(fi));
}

// @req NSX-8.6-005
// @req NSX-8.6-006
OptVal<ConstValue> FrontendLowerer::evalConstTypeQuery(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (e->children.empty() || !e->children[0])
    return {};
  if (e->kind == ExprAST::Kind::Clog2) {
    addReq("NSX-8.6-006");
    FeAPInt nv(256, 0);
    if (!evalConstIntVal(e->children[0].get(), constEnv, nv, modEnv) ||
        nv.isNegative() || nv.isZero()) {
      return {};
    }
    unsigned res =
        nv.ugt(FeAPInt(256, 1)) ? (nv - FeAPInt(256, 1)).getActiveBits() : 0U;
    ConstValue cv;
    cv.intVal = FeAPInt(256, res);
    return cv;
  }

  addReq("NSX-8.6-005");
  const ExprAST *arg = e->children[0].get();
  if (e->isBracketWidthCast) {
    FeAPInt wv(256, 0);
    if (!evalConstIntVal(arg, constEnv, wv, modEnv) || wv.isNegative() ||
        wv.isZero() || wv.getActiveBits() > 16U) {
      return {};
    }
    ConstValue cv;
    cv.intVal = wv;
    return cv;
  }
  if (arg->kind == ExprAST::Kind::Ident) {
    if (auto w = lookupIdentWidthOf(arg->name, enums_, structs_, modEnv)) {
      ConstValue cv;
      cv.intVal = FeAPInt(256, *w);
      return cv;
    }
  }
  auto sub = evalConstExpr(arg, constEnv, modEnv);
  if (sub && sub->isSized && sub->width > 0) {
    ConstValue cv;
    cv.intVal = FeAPInt(256, sub->width);
    return cv;
  }
  return {};
}

// @req NSX-8.6-005
// @req NSX-8.6-006
LoweredExprResult FrontendLowerer::lowerTypeQueryExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (auto cv = evalConstTypeQuery(e, env.consts, &env)) {
    return {makeUIntLitExpr(cv->intVal.getZExtValue(), e->loc),
            SigType{SigType::Kind::UnsizedInt, 0, ""}};
  }
  if (e->kind == ExprAST::Kind::WidthOf && !e->isBracketWidthCast &&
      !e->children.empty() && e->children[0]) {
    std::vector<std::unique_ptr<StmtAST>> savedPre;
    std::swap(savedPre, env.pendingPreStmts);
    size_t hwBefore = env.helperWires.size();
    auto sub = lowerExpr(e->children[0].get(), env);
    if (env.helperWires.size() > hwBefore)
      env.helperWires.resize(hwBefore);
    std::swap(savedPre, env.pendingPreStmts);
    if (sub.type.width > 0) {
      addReq("NSX-8.6-005");
      return {makeUIntLitExpr(sub.type.width, e->loc),
              SigType{SigType::Kind::UnsizedInt, 0, ""}};
    }
  }
  const char *req =
      (e->kind == ExprAST::Kind::Clog2) ? "NSX-8.6-006" : "NSX-8.6-005";
  addReq(req);
  diag_.error("E4011", "sema", e->loc,
              (e->kind == ExprAST::Kind::Clog2)
                  ? "'_clog2' argument must be a positive compile-time integer"
                  : "'_widthof' requires a defined type or fixed-width signal",
              req);
  return {makeIdentExpr("<invalid>", e->loc), {}};
}

// @req NSX-8.6-004
OptVal<ConstValue> FrontendLowerer::evalConstStructLit(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  auto sit = structs_.find(e->name);
  if (sit == structs_.end() || e->callArgs.size() != sit->second.fields.size())
    return {};
  const auto &sInfo = sit->second;
  std::unordered_map<std::string, const ExprAST *> provided;
  for (const auto &ca : e->callArgs) {
    if (ca.paramName.empty() ||
        !provided.emplace(ca.paramName, ca.expr.get()).second) {
      return {};
    }
  }
  FeAPInt packed(std::max(256U, sInfo.totalWidth), 0);
  for (const auto &f : sInfo.fields) {
    auto pit = provided.find(f.name);
    if (pit == provided.end())
      return {};
    auto fv = evalConstExpr(pit->second, constEnv, modEnv);
    if (!fv || !constFieldMatchesExpectedType(f, *fv))
      return {};
    packed = (packed << f.width) |
             fv->intVal.zextOrTrunc(f.width).zextOrTrunc(packed.getBitWidth());
  }
  ConstValue res;
  res.isSized = true;
  res.width = sInfo.totalWidth;
  res.intVal = packed.zextOrTrunc(256);
  res.structType = sInfo.name;
  return res;
}

namespace {

bool lowerOneStructLitFieldExpr(FrontendLowerer &low,
                                  ModuleLoweringEnv &env,
                                  const std::string &structName,
                                  const StructFieldInfo &f,
                                  const CallArgAST &ca,
                                  std::unique_ptr<ExprAST> &elemOut) {
  SigType expT = (f.arrayCount == 0)
                       ? f.elemType
                       : SigType{SigType::Kind::Bits, f.width, ""};
  auto lv = low.lowerExpr(ca.expr.get(), env);
  std::string ctxMsg = "in field '";
  ctxMsg.append(f.name).append("' of '").append(structName).append("'");
  if (!low.checkTypeCompatibility(expT, lv.type, ca.loc, ctxMsg))
    return false;
  if (expT.kind != SigType::Kind::Bits) {
    elemOut = std::move(lv.expr);
    return true;
  }
  FeAPInt cv(256, 0);
  if (low.evalConstIntVal(ca.expr.get(), env.consts, cv, &env)) {
    if (cv.isNegative() || cv.getActiveBits() > f.width) {
      std::string msg = "constant value overflows ";
      msg.append(std::to_string(f.width))
          .append("-bit field '")
          .append(f.name)
          .append("'");
      low.diag().error("E4001", "sema", ca.loc, msg, "NSX-8.6-004");
      return false;
    }
    elemOut = FrontendLowerer::makeBitsLitExpr(f.width, cv, ca.loc);
    return true;
  }
  if (lv.type.width > 0 && lv.type.width != f.width) {
    std::string msg = "field '";
    msg.append(f.name)
        .append("' expects ")
        .append(std::to_string(f.width))
        .append("-bit value, got ")
        .append(std::to_string(lv.type.width))
        .append("-bit value");
    low.diag().error("E4001", "sema", ca.loc, msg, "NSX-8.6-004");
    return false;
  }
  elemOut = (lv.type.width == 0)
                ? wrapWidthCast(std::move(lv.expr), f.width, ca.loc)
                : std::move(lv.expr);
  return true;
}

} // namespace

// @req NSX-8.6-004
LoweredExprResult FrontendLowerer::lowerStructLitExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  addReq("NSX-8.6-004");
  auto sit = structs_.find(e->name);
  if (sit == structs_.end()) {
    diag_.error("E4021", "sema", e->loc,
                "unknown struct type '" + e->name + "' in struct literal",
                "NSX-8.6-004");
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }
  const auto &sInfo = sit->second;
  std::unordered_map<std::string, const CallArgAST *> argMap;
  for (const auto &ca : e->callArgs) {
    if (findStructField(sInfo, ca.paramName) == nullptr ||
        !argMap.emplace(ca.paramName, &ca).second) {
      std::string msg = (findStructField(sInfo, ca.paramName) == nullptr)
                            ? "unknown field '"
                            : "duplicate field '";
      msg.append(ca.paramName)
          .append("' in struct literal '")
          .append(sInfo.name)
          .append("'");
      diag_.error("E4033", "sema", ca.loc, msg, "NSX-8.6-004");
      return {makeIdentExpr("<invalid>", e->loc), {}};
    }
  }
  std::vector<std::unique_ptr<ExprAST>> elems;
  elems.reserve(sInfo.fields.size());
  for (const auto &f : sInfo.fields) {
    auto ait = argMap.find(f.name);
    if (ait == argMap.end()) {
      std::string msg = "missing field '";
      msg.append(f.name)
          .append("' in struct literal '")
          .append(sInfo.name)
          .append("'");
      diag_.error("E4033", "sema", e->loc, msg, "NSX-8.6-004");
      return {makeIdentExpr("<invalid>", e->loc), {}};
    }
    std::unique_ptr<ExprAST> elem;
    if (!lowerOneStructLitFieldExpr(*this, env, sInfo.name, f, *ait->second,
                                      elem)) {
      return {makeIdentExpr("<invalid>", e->loc), {}};
    }
    elems.push_back(std::move(elem));
  }

  SigType resType{SigType::Kind::Struct, sInfo.totalWidth, sInfo.name};
  if (elems.size() == 1)
    return {std::move(elems[0]), resType};
  auto cat = std::make_unique<ExprAST>();
  cat->kind = ExprAST::Kind::Concat;
  cat->loc = e->loc;
  cat->children = std::move(elems);
  return {std::move(cat), resType};
}

LoweredExprResult FrontendLowerer::lowerOneFieldShorthandStructLit(
    const std::string &structName, const ExprAST *fieldIdent,
    const SourceLoc &loc, ModuleLoweringEnv &env) {
  ExprAST synth;
  synth.kind = ExprAST::Kind::StructLit;
  synth.name = structName;
  synth.loc = loc;
  CallArgAST fa;
  fa.paramName = fieldIdent->name;
  fa.loc = fieldIdent->loc;
  fa.expr = cloneExprBasic(fieldIdent);
  synth.callArgs.push_back(std::move(fa));
  return lowerStructLitExpr(&synth, env);
}

// @req NSX-8.7-002
void FrontendLowerer::expandControlPortDecl(
    const ControlPortDeclAST &cp,
    const std::unordered_map<std::string, ConstValue> &cEnv,
    DeclareAST &outDecl, DeclareInfo &dInfo) {
  if (!cp.arrayCountExpr) {
    ControlPortDeclAST ncp;
    ncp.kind = cp.kind;
    ncp.name = cp.name;
    ncp.loc = cp.loc;
    ncp.portsCountBefore = outDecl.ports.size();
    ncp.paramNames = cp.paramNames;
    ncp.paramLocs = cp.paramLocs;
    ncp.returnName = cp.returnName;
    ncp.returnLoc = cp.returnLoc;
    dInfo.scalarCtrlPorts.insert(cp.name);
    dInfo.ctrlKinds[cp.name] = cp.kind;
    dInfo.ctrlParams[cp.name] = cp.paramNames;
    if (!cp.returnName.empty())
      dInfo.ctrlReturn[cp.name] = cp.returnName;
    dInfo.usedDeclNames.insert(cp.name);
    outDecl.controlPorts.push_back(std::move(ncp));
    return;
  }

  addReq("NSX-8.7-002");
  FeAPInt nv(256, 0);
  if (!evalConstIntVal(cp.arrayCountExpr.get(), cEnv, nv) || nv.isNegative() ||
      nv.isZero() || nv.ugt(FeAPInt(256, 4096))) {
    diag_.error("E4011", "sema", cp.arrayCountLoc,
                "control port array count must be a positive compile-time "
                "integer",
                "NSX-8.7-002");
    return;
  }
  auto count = static_cast<unsigned>(nv.getZExtValue());
  for (size_t pi = 0; pi < cp.paramNames.size(); ++pi) {
    auto ait = dInfo.portArrays.find(cp.paramNames[pi]);
    if (ait == dInfo.portArrays.end() || ait->second.count != count) {
      diag_.error("E4034", "sema", cp.paramLocs[pi],
                  "formal argument '" + cp.paramNames[pi] +
                      "' of control port array '" + cp.name + "'[" +
                      std::to_string(count) +
                      "] must be a port array of matching length",
                  "NSX-8.7-002");
      return;
    }
  }
  if (!cp.returnName.empty()) {
    auto rit = dInfo.portArrays.find(cp.returnName);
    if (rit == dInfo.portArrays.end() || rit->second.count != count) {
      diag_.error("E4034", "sema", cp.returnLoc,
                  "return port '" + cp.returnName +
                      "' of control port array '" + cp.name + "'[" +
                      std::to_string(count) +
                      "] must be a port array of matching length",
                  "NSX-8.7-002");
      return;
    }
  }

  CtrlArrayInfo cai;
  cai.count = count;
  cai.baseParamNames = cp.paramNames;
  cai.baseReturnName = cp.returnName;
  dInfo.ctrlKinds[cp.name] = cp.kind;
  for (unsigned k = 0; k < count; ++k) {
    std::string elemFn =
        mangleNslIdent(cp.name, std::to_string(k), &dInfo.usedDeclNames);
    cai.elemNames.push_back(elemFn);
    ControlPortDeclAST ecp;
    ecp.kind = cp.kind;
    ecp.name = elemFn;
    ecp.loc = cp.loc;
    ecp.portsCountBefore = outDecl.ports.size();
    for (size_t pi = 0; pi < cp.paramNames.size(); ++pi) {
      ecp.paramNames.push_back(
          dInfo.portArrays.at(cp.paramNames[pi]).elemNames[k]);
      ecp.paramLocs.push_back(cp.paramLocs[pi]);
    }
    if (!cp.returnName.empty()) {
      ecp.returnName = dInfo.portArrays.at(cp.returnName).elemNames[k];
      ecp.returnLoc = cp.returnLoc;
    }
    dInfo.ctrlParams[elemFn] = ecp.paramNames;
    if (!ecp.returnName.empty())
      dInfo.ctrlReturn[elemFn] = ecp.returnName;
    outDecl.controlPorts.push_back(std::move(ecp));
  }
  dInfo.ctrlArrays[cp.name] = std::move(cai);
}

// @req NSX-8.7-002
void FrontendLowerer::expandSelfControlPortDecl(
    const ControlPortDeclAST &cp, ModuleLoweringEnv &env,
    std::vector<ControlPortDeclAST> &outFuncSelfs) {
  if (!cp.arrayCountExpr) {
    ControlPortDeclAST ncp;
    ncp.kind = cp.kind;
    ncp.name = cp.name;
    ncp.loc = cp.loc;
    ncp.paramNames = cp.paramNames;
    ncp.paramLocs = cp.paramLocs;
    ncp.returnName = cp.returnName;
    ncp.returnLoc = cp.returnLoc;
    env.ctrlParams[cp.name] = cp.paramNames;
    if (!cp.returnName.empty())
      env.ctrlReturn[cp.name] = cp.returnName;
    env.sigs[cp.name] = SigType{SigType::Kind::Bits, 1U, ""};
    env.usedNames.insert(cp.name);
    outFuncSelfs.push_back(std::move(ncp));
    return;
  }

  addReq("NSX-8.7-002");
  FeAPInt nv(256, 0);
  if (!evalConstIntVal(cp.arrayCountExpr.get(), env.consts, nv, &env) ||
      nv.isNegative() || nv.isZero() || nv.ugt(FeAPInt(256, 4096))) {
    diag_.error("E4011", "sema", cp.arrayCountLoc,
                "'func_self' array count must be a positive compile-time "
                "integer",
                "NSX-8.7-002");
    return;
  }
  auto count = static_cast<unsigned>(nv.getZExtValue());
  auto isValidWireArr = [&](const std::string &nm) {
    auto ait = env.arrays.find(nm);
    return ait != env.arrays.end() && ait->second.count == count &&
           (ait->second.kind == ArrayInfo::Kind::InternalWire ||
            ait->second.kind == ArrayInfo::Kind::StructVarWire);
  };
  for (size_t pi = 0; pi < cp.paramNames.size(); ++pi) {
    if (!isValidWireArr(cp.paramNames[pi])) {
      diag_.error("E4034", "sema", cp.paramLocs[pi],
                  "formal argument '" + cp.paramNames[pi] +
                      "' of 'func_self' array '" + cp.name +
                      "' must be a wire array of length " +
                      std::to_string(count),
                  "NSX-8.7-002");
      return;
    }
  }
  if (!cp.returnName.empty() && !isValidWireArr(cp.returnName)) {
    diag_.error("E4034", "sema", cp.returnLoc,
                "return wire '" + cp.returnName + "' of 'func_self' array '" +
                    cp.name + "' must be a wire array of length " +
                    std::to_string(count),
                "NSX-8.7-002");
    return;
  }

  CtrlArrayInfo cai;
  cai.count = count;
  cai.baseParamNames = cp.paramNames;
  cai.baseReturnName = cp.returnName;
  for (unsigned k = 0; k < count; ++k) {
    std::string elemFn =
        mangleNslIdent(cp.name, std::to_string(k), &env.usedNames);
    cai.elemNames.push_back(elemFn);
    ControlPortDeclAST ecp;
    ecp.kind = cp.kind;
    ecp.name = elemFn;
    ecp.loc = cp.loc;
    for (size_t pi = 0; pi < cp.paramNames.size(); ++pi) {
      ecp.paramNames.push_back(env.arrays.at(cp.paramNames[pi]).elemNames[k]);
      ecp.paramLocs.push_back(cp.paramLocs[pi]);
    }
    if (!cp.returnName.empty()) {
      ecp.returnName = env.arrays.at(cp.returnName).elemNames[k];
      ecp.returnLoc = cp.returnLoc;
    }
    env.ctrlParams[elemFn] = ecp.paramNames;
    if (!ecp.returnName.empty())
      env.ctrlReturn[elemFn] = ecp.returnName;
    env.sigs[elemFn] = SigType{SigType::Kind::Bits, 1U, ""};
    outFuncSelfs.push_back(std::move(ecp));
  }
  env.ctrlArrays[cp.name] = std::move(cai);
}

// @req NSX-8.7-003
bool FrontendLowerer::resolveFuncBodyTarget(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::string &resolvedFuncNameOut) {
  resolvedFuncNameOut = st->funcName;
  const std::unordered_map<std::string, CtrlArrayInfo> *ctrlMap =
      &env.ctrlArrays;
  if (!st->funcInstName.empty()) {
    auto cit = env.childModules.find(st->funcInstName);
    if (cit != env.childModules.end()) {
      auto dit = declares_.find(cit->second);
      if (dit != declares_.end())
        ctrlMap = &dit->second.ctrlArrays;
    }
  }
  auto ait = ctrlMap->find(st->funcName);
  if (!st->funcPortIndexExpr) {
    if (ait != ctrlMap->end()) {
      addReq("NSX-8.7-003");
      diag_.error("E4016", "sema", st->funcNameLoc,
                  "control port array '" + st->funcName +
                      "' requires an element index",
                  "NSX-8.7-003");
      return false;
    }
    return true;
  }
  addReq("NSX-8.7-003");
  if (ait == ctrlMap->end()) {
    diag_.error("E4016", "sema", st->funcNameLoc,
                "'" + st->funcName + "' is not a control port array",
                "NSX-8.7-003");
    return false;
  }
  FeAPInt kv(256, 0);
  if (!evalConstIntVal(st->funcPortIndexExpr.get(), env.consts, kv, &env)) {
    diag_.error("E4010", "sema", st->funcPortIndexExpr->loc,
                "control port array index must be a compile-time integer",
                "NSX-8.7-003");
    return false;
  }
  if (kv.isNegative() || kv.uge(FeAPInt(256, ait->second.count))) {
    diag_.error("E4012", "sema", st->funcPortIndexExpr->loc,
                "control port array index out of bounds", "NSX-8.7-003");
    return false;
  }
  resolvedFuncNameOut =
      ait->second.elemNames[static_cast<size_t>(kv.getZExtValue())];
  return true;
}

namespace {

std::unique_ptr<StmtAST> buildScalarTypedDeclStmt(
    const StructVarDeclAST &svd, const SigType &elemType,
    const SourceLoc &loc, const std::string &elemName,
    const StructVarItemAST &v, const ExprAST *initTemplate) {
  auto dst = std::make_unique<StmtAST>();
  dst->kind = StmtAST::Kind::Decl;
  dst->loc = loc;
  if (elemType.kind == SigType::Kind::Struct) {
    dst->declItem.kind = DeclItemAST::Kind::StructVar;
    dst->declItem.structVar.structName = elemType.typeName;
    dst->declItem.structVar.typeLoc = svd.typeLoc;
    dst->declItem.structVar.isReg = svd.isReg;
    StructVarItemAST nv;
    nv.name = elemName;
    nv.loc = v.loc;
    if (svd.isReg && v.hasInit && initTemplate != nullptr) {
      nv.hasInit = true;
      nv.initLoc = v.initLoc;
      nv.initExpr = FrontendLowerer::cloneExprBasic(initTemplate);
    }
    dst->declItem.structVar.vars.push_back(std::move(nv));
    return dst;
  }
  if (svd.isReg) {
    dst->declItem.kind = DeclItemAST::Kind::Reg;
    RegDeclAST rd;
    rd.sig.name = elemName;
    rd.sig.loc = v.loc;
    rd.sig.hasExplicitWidth = (elemType.width != 1U);
    rd.sig.width = static_cast<int64_t>(elemType.width);
    rd.sig.widthLoc = v.loc;
    if (v.hasInit && initTemplate != nullptr) {
      rd.hasInit = true;
      rd.initLoc = v.initLoc;
      rd.initExpr = FrontendLowerer::cloneExprBasic(initTemplate);
    }
    dst->declItem.regs.push_back(std::move(rd));
    return dst;
  }
  dst->declItem.kind = DeclItemAST::Kind::Wire;
  SignalDeclAST sd;
  sd.name = elemName;
  sd.loc = v.loc;
  sd.hasExplicitWidth = (elemType.width != 1U);
  sd.width = static_cast<int64_t>(elemType.width);
  sd.widthLoc = v.loc;
  dst->declItem.wires.push_back(std::move(sd));
  return dst;
}

ArrayInfo::Kind classifyInternalArrayKind(const SigType &elemType,
                                              bool isReg) {
  if (elemType.kind == SigType::Kind::Struct) {
    return isReg ? ArrayInfo::Kind::StructVarReg
                 : ArrayInfo::Kind::StructVarWire;
  }
  return isReg ? ArrayInfo::Kind::InternalReg
               : ArrayInfo::Kind::InternalWire;
}

} // namespace

// @req NSX-8.7-001
bool FrontendLowerer::tryExpandTypedArrayVarDecl(
    const StructVarDeclAST &svd, const SigType &elemType,
    const SourceLoc &loc, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  bool anyArray = std::any_of(
      svd.vars.begin(), svd.vars.end(),
      [](const StructVarItemAST &v) { return v.countExpr != nullptr; });
  if (!anyArray)
    return false;

  addReq("NSX-8.7-001");
  if (svd.isVariable) {
    diag_.error("E4011", "sema", loc,
                "elaboration 'variable' cannot be declared as an array",
                "NSX-8.7-001");
    return true;
  }

  for (const auto &v : svd.vars) {
    std::unique_ptr<ExprAST> initTpl;
    std::unique_ptr<ExprAST> synthInit;
    if (const ExprAST *ie =
            resolveTypedVarInitExpr(v, elemType, synthInit)) {
      auto lowInit = lowerExpr(ie, env);
      std::string ctxMsg = "in initializer of '";
      ctxMsg.append(v.name).append("'");
      checkTypeCompatibility(elemType, lowInit.type, v.initLoc, ctxMsg);
      auto constInit = evalConstExpr(ie, env.consts, &env);
      initTpl = constInit ? makeBitsLitExpr(elemType.width, constInit->intVal,
                                            v.initLoc)
                          : std::move(lowInit.expr);
    }
    if (!v.countExpr) {
      env.sigs[v.name] = elemType;
      out.push_back(buildScalarTypedDeclStmt(svd, elemType, loc, v.name, v,
                                               initTpl.get()));
      continue;
    }
    FeAPInt cntVal(256, 0);
    if (!evalConstIntVal(v.countExpr.get(), env.consts, cntVal, &env) ||
        cntVal.isNegative() || cntVal.isZero() ||
        cntVal.ugt(FeAPInt(256, 4096))) {
      diag_.error("E4011", "sema", v.countLoc,
                  "array element count must be a positive compile-time integer",
                  "NSX-8.7-001");
      continue;
    }
    auto cnt = static_cast<unsigned>(cntVal.getZExtValue());
    ArrayInfo ai;
    ai.kind = classifyInternalArrayKind(elemType, svd.isReg);
    ai.elemType = elemType;
    ai.count = cnt;
    for (unsigned k = 0; k < cnt; ++k) {
      std::string elemName =
          mangleNslIdent(v.name, std::to_string(k), &env.usedNames);
      ai.elemNames.push_back(elemName);
      env.sigs[elemName] = elemType;
      out.push_back(buildScalarTypedDeclStmt(svd, elemType, loc, elemName, v,
                                               initTpl.get()));
    }
    env.arrays[v.name] = std::move(ai);
  }
  return true;
}

namespace {

LoweredExprResult buildDynamicReadMux(
    FrontendLowerer &low, ModuleLoweringEnv &env,
    LoweredExprResult loweredIdx, unsigned count,
    std::vector<LoweredExprResult> &elemExprs, const SourceLoc &loc) {
  low.addReq("NSX-8.7-004");
  if (loweredIdx.type.kind == SigType::Kind::Enum ||
      loweredIdx.type.kind == SigType::Kind::Struct) {
    low.diag().error("E4031", "sema", loc,
                     "array index must be an integer or bit-vector expression",
                     "NSX-8.7-004");
    return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  SigType elemType = elemExprs.front().type;
  unsigned elemW = std::max(1U, elemType.width);
  unsigned idxW = (loweredIdx.type.width > 0) ? loweredIdx.type.width : 32U;
  if (loweredIdx.type.width == 0)
    loweredIdx.expr = wrapWidthCast(std::move(loweredIdx.expr), idxW, loc);

  if (!env.allowHoistMatchStmts) {
    std::string idxName;
    if (loweredIdx.expr->kind == ExprAST::Kind::Ident)
      idxName = loweredIdx.expr->name;
    std::unique_ptr<ExprAST> acc = std::move(elemExprs.back().expr);
    for (unsigned rev = count - 1U; rev > 0; --rev) {
      unsigned k = rev - 1U;
      if (!indexFitsInWidth(k, idxW))
        continue;
      auto eq = std::make_unique<ExprAST>();
      eq->kind = ExprAST::Kind::Binary;
      eq->binaryOp = BinaryOpKind::Eq;
      eq->loc = loc;
      eq->children.push_back(
          !idxName.empty()
              ? FrontendLowerer::makeIdentExpr(idxName, loc)
              : FrontendLowerer::cloneExprBasic(loweredIdx.expr.get()));
      eq->children.push_back(
          FrontendLowerer::makeBitsLitExpr(idxW, FeAPInt(idxW, k), loc));
      auto cn = std::make_unique<ExprAST>();
      cn->kind = ExprAST::Kind::Cond;
      cn->loc = loc;
      cn->children.push_back(std::move(eq));
      cn->children.push_back(std::move(elemExprs[k].expr));
      cn->children.push_back(std::move(acc));
      acc = std::move(cn);
    }
    return {std::move(acc), elemType};
  }

  std::string idxWName = low.bindExprToHelperWire(
      env, std::move(loweredIdx.expr), idxW, loc, "nsx_ai");
  std::string resWName = low.allocateHelperWire(env, "nsx_ar", elemW, loc);
  auto anySt = std::make_unique<StmtAST>();
  anySt->kind = StmtAST::Kind::Any;
  anySt->loc = loc;
  for (unsigned k = 0; k < count; ++k) {
    if (!indexFitsInWidth(k, idxW))
      continue;
    GuardedBranchAST gb;
    gb.loc = loc;
    gb.cond = makeEqConstCond(idxWName, idxW, k, loc);
    gb.body = makeSimpleAssignStmt(
        FrontendLowerer::makeIdentExpr(resWName, loc), resWName,
        std::move(elemExprs[k].expr), /*isSync=*/false, loc);
    anySt->branches.push_back(std::move(gb));
  }
  if (!anySt->branches.empty())
    env.pendingPreStmts.push_back(std::move(anySt));
  return {FrontendLowerer::makeIdentExpr(resWName, loc), elemType};
}

LoweredExprResult lowerBitSelectOrSliceOnValue(
    FrontendLowerer &low, ModuleLoweringEnv &env, LoweredExprResult cur,
    const AccessStep &st) {
  if (cur.type.kind == SigType::Kind::Enum ||
      cur.type.kind == SigType::Kind::Struct) {
    low.addReq("NSX-8.3-006");
    low.diag().error("E4031", "sema", st.loc,
                     "cannot index or slice '" + cur.type.typeName +
                         "' without explicit width cast",
                     "NSX-8.3-006");
    return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  auto i1 = low.lowerExpr(st.indexExpr, env);
  if (!st.sliceLoExpr) {
    auto bs = std::make_unique<ExprAST>();
    bs->kind = ExprAST::Kind::BitSelect;
    bs->loc = st.loc;
    bs->idx1Loc = st.loc;
    bs->children.push_back(std::move(cur.expr));
    bs->children.push_back(std::move(i1.expr));
    return {std::move(bs), SigType{SigType::Kind::Bits, 1U, ""}};
  }
  auto i2 = low.lowerExpr(st.sliceLoExpr, env);
  unsigned sw = 0;
  FeAPInt hv(256, 0);
  FeAPInt lv(256, 0);
  if (low.evalConstIntVal(st.indexExpr, env.consts, hv, &env) &&
      low.evalConstIntVal(st.sliceLoExpr, env.consts, lv, &env) && hv.sge(lv)) {
    sw = static_cast<unsigned>((hv - lv).getZExtValue()) + 1U;
  }
  auto sl = std::make_unique<ExprAST>();
  sl->kind = ExprAST::Kind::Slice;
  sl->loc = st.loc;
  sl->idx1Loc = st.loc;
  sl->idx2Loc = st.loc;
  sl->children.push_back(std::move(cur.expr));
  sl->children.push_back(std::move(i1.expr));
  sl->children.push_back(std::move(i2.expr));
  return {std::move(sl), SigType{SigType::Kind::Bits, sw, ""}};
}

struct StructVarSliceView {
  std::string varName;
  const StructInfo *rootStruct = nullptr;
  const std::vector<AccessStep> *steps = nullptr;
  SourceLoc wholeLoc;
};

struct LeafSpan {
  size_t offset = 0;
  size_t count = 0;
  SigType type;
};

LoweredExprResult buildStructVarLeavesConcat(
    const StructVarSliceView &view, const LeafSpan &span,
    const SourceLoc &loc) {
  if (span.count == 1) {
    return {makeMemberRefExpr(
                view.varName, view.rootStruct->leaves[span.offset].flatName,
                loc),
            span.type};
  }
  auto cat = std::make_unique<ExprAST>();
  cat->kind = ExprAST::Kind::Concat;
  cat->loc = loc;
  for (size_t i = 0; i < span.count; ++i) {
    cat->children.push_back(makeMemberRefExpr(
        view.varName, view.rootStruct->leaves[span.offset + i].flatName, loc));
  }
  return {std::move(cat), span.type};
}

LoweredExprResult applyRemainingStepsOnStructVar(
    FrontendLowerer &low, ModuleLoweringEnv &env,
    const StructVarSliceView &view, size_t stepIdx, const LeafSpan &span) {
  if (stepIdx >= view.steps->size())
    return buildStructVarLeavesConcat(view, span, view.wholeLoc);

  const AccessStep &st = (*view.steps)[stepIdx];
  if (!st.isMember) {
    auto baseVal = buildStructVarLeavesConcat(view, span, st.loc);
    return lowerBitSelectOrSliceOnValue(low, env, std::move(baseVal), st);
  }
  if (span.type.kind != SigType::Kind::Struct ||
      !low.structs().count(span.type.typeName)) {
    low.diag().error("E4021", "sema", st.loc,
                     "member access on non-struct value");
    return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  const auto &si = low.structs().at(span.type.typeName);
  const auto *fi = findStructField(si, st.memberName);
  if (!fi) {
    low.diag().error("E4021", "sema", st.loc,
                     "struct '" + si.name + "' has no member '" +
                         st.memberName + "'");
    return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  if (fi->arrayCount == 0) {
    LeafSpan sub{span.offset + fi->leafOffset, fi->leafCount, fi->elemType};
    return applyRemainingStepsOnStructVar(low, env, view, stepIdx + 1, sub);
  }
  if (stepIdx + 1 == view.steps->size()) {
    LeafSpan packed{span.offset + fi->leafOffset, fi->leafCount,
                      SigType{SigType::Kind::Bits, fi->width, ""}};
    return buildStructVarLeavesConcat(view, packed, view.wholeLoc);
  }
  if (stepIdx + 1 >= view.steps->size() || (*view.steps)[stepIdx + 1].isMember ||
      (*view.steps)[stepIdx + 1].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", st.loc,
                     "struct member array '" + fi->name +
                         "' requires an element index");
    return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  const AccessStep &idxStep = (*view.steps)[stepIdx + 1];
  size_t elemLeaves = fi->leafCount / fi->arrayCount;
  FeAPInt kv(256, 0);
  if (low.evalConstIntVal(idxStep.indexExpr, env.consts, kv, &env)) {
    if (kv.isNegative() || kv.uge(FeAPInt(256, fi->arrayCount))) {
      low.diag().error("E4012", "sema", idxStep.loc,
                       "struct member array index out of bounds");
      return {FrontendLowerer::makeIdentExpr("<invalid>", idxStep.loc), {}};
    }
    auto k = static_cast<size_t>(kv.getZExtValue());
    LeafSpan sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    return applyRemainingStepsOnStructVar(low, env, view, stepIdx + 2, sub);
  }
  auto lowIdx = low.lowerExpr(idxStep.indexExpr, env);
  std::vector<LoweredExprResult> elemRes;
  elemRes.reserve(fi->arrayCount);
  for (unsigned k = 0; k < fi->arrayCount; ++k) {
    LeafSpan sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    elemRes.push_back(
        applyRemainingStepsOnStructVar(low, env, view, stepIdx + 2, sub));
  }
  return buildDynamicReadMux(low, env, std::move(lowIdx), fi->arrayCount,
                               elemRes, idxStep.loc);
}

LoweredExprResult applyStepsOnFlatValue(
    FrontendLowerer &low, ModuleLoweringEnv &env, LoweredExprResult cur,
    const std::vector<AccessStep> &steps, size_t stepIdx) {
  while (stepIdx < steps.size()) {
    const AccessStep &st = steps[stepIdx];
    if (!st.isMember) {
      cur = lowerBitSelectOrSliceOnValue(low, env, std::move(cur), st);
      ++stepIdx;
      continue;
    }
    if (cur.type.kind != SigType::Kind::Struct ||
        !low.structs().count(cur.type.typeName)) {
      low.diag().error("E4021", "sema", st.loc,
                       "member access '." + st.memberName +
                           "' requires a struct value");
      return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
    }
    low.addReq("NSX-8.6-002");
    const auto &si = low.structs().at(cur.type.typeName);
    const auto *fi = findStructField(si, st.memberName);
    if (!fi) {
      low.diag().error("E4021", "sema", st.loc,
                       "struct '" + si.name + "' has no member '" +
                           st.memberName + "'");
      return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
    }
    std::string bw = low.bindExprToHelperWire(
        env, std::move(cur.expr), si.totalWidth, st.loc, "nsx_sv");
    if (fi->arrayCount == 0) {
      cur = {FrontendLowerer::makeSliceOrBitExpr(
                 FrontendLowerer::makeIdentExpr(bw, st.loc), fi->msb, fi->lsb,
                 st.loc),
             fi->elemType};
      ++stepIdx;
      continue;
    }
    if (stepIdx + 1 == steps.size()) {
      return {FrontendLowerer::makeSliceOrBitExpr(
                  FrontendLowerer::makeIdentExpr(bw, st.loc), fi->msb, fi->lsb,
                  st.loc),
              SigType{SigType::Kind::Bits, fi->width, ""}};
    }
    if (steps[stepIdx + 1].isMember ||
        steps[stepIdx + 1].sliceLoExpr != nullptr) {
      low.diag().error("E4016", "sema", st.loc,
                       "struct member array '" + fi->name +
                           "' requires an element index");
      return {FrontendLowerer::makeIdentExpr("<invalid>", st.loc), {}};
    }
    const AccessStep &idxSt = steps[stepIdx + 1];
    unsigned elemW = fi->elemType.width;
    FeAPInt kv(256, 0);
    if (low.evalConstIntVal(idxSt.indexExpr, env.consts, kv, &env)) {
      if (kv.isNegative() || kv.uge(FeAPInt(256, fi->arrayCount))) {
        low.diag().error("E4012", "sema", idxSt.loc,
                         "struct member array index out of bounds");
        return {FrontendLowerer::makeIdentExpr("<invalid>", idxSt.loc), {}};
      }
      auto k = static_cast<unsigned>(kv.getZExtValue());
      unsigned hi = fi->msb - (k * elemW);
      unsigned lo = hi - elemW + 1U;
      cur = {FrontendLowerer::makeSliceOrBitExpr(
                 FrontendLowerer::makeIdentExpr(bw, st.loc), hi, lo,
                 idxSt.loc),
             fi->elemType};
      stepIdx += 2;
      continue;
    }
    auto lowIdx = low.lowerExpr(idxSt.indexExpr, env);
    std::vector<LoweredExprResult> elems;
    elems.reserve(fi->arrayCount);
    for (unsigned k = 0; k < fi->arrayCount; ++k) {
      unsigned hi = fi->msb - (k * elemW);
      unsigned lo = hi - elemW + 1U;
      elems.push_back(applyStepsOnFlatValue(
          low, env,
          {FrontendLowerer::makeSliceOrBitExpr(
               FrontendLowerer::makeIdentExpr(bw, st.loc), hi, lo, idxSt.loc),
           fi->elemType},
          steps, stepIdx + 2));
    }
    return buildDynamicReadMux(low, env, std::move(lowIdx), fi->arrayCount,
                                 elems, idxSt.loc);
  }
  return cur;
}

struct StructVarWriteCtx {
  FrontendLowerer *low = nullptr;
  ModuleLoweringEnv *env = nullptr;
  std::string varName;
  const StructInfo *rootStruct = nullptr;
  const std::vector<AccessStep> *steps = nullptr;
  const StmtAST *origSt = nullptr;
  std::string cachedRhsWire;
  bool rhsEvaluated = false;

  bool ensureRhsReady(const SigType &expectedType) {
    if (rhsEvaluated)
      return true;
    rhsEvaluated = true;
    auto rhsRes = low->lowerExpr(origSt->rhs.get(), *env);
    if (!low->checkTypeCompatibility(expectedType, rhsRes.type, origSt->opLoc,
                                     "in assignment")) {
      return false;
    }
    unsigned targetW = std::max(1U, expectedType.width);
    if (rhsRes.type.width == 0 && expectedType.width > 0) {
      FeAPInt cv(256, 0);
      if (low->evalConstIntVal(origSt->rhs.get(), env->consts, cv, env)) {
        rhsRes.expr =
            FrontendLowerer::makeBitsLitExpr(targetW, cv, origSt->opLoc);
      } else {
        rhsRes.expr =
            wrapWidthCast(std::move(rhsRes.expr), targetW, origSt->opLoc);
      }
    }
    cachedRhsWire = low->bindExprToHelperWire(
        *env, std::move(rhsRes.expr), targetW, origSt->opLoc, "nsx_aw");
    return true;
  }
};

bool emitStructVarLeafWrites(StructVarWriteCtx &ctx, const LeafSpan &span,
                               std::vector<std::unique_ptr<StmtAST>> &out) {
  if (!ctx.ensureRhsReady(span.type))
    return false;
  const StmtAST *st = ctx.origSt;
  if (span.count == 1) {
    const auto &lf = ctx.rootStruct->leaves[span.offset];
    out.push_back(makeSimpleAssignStmt(
        makeMemberRefExpr(ctx.varName, lf.flatName, st->lhsLoc), ctx.varName,
        FrontendLowerer::makeIdentExpr(ctx.cachedRhsWire, st->opLoc),
        st->isSync, st->loc));
    return true;
  }
  unsigned curHi = std::max(1U, span.type.width);
  for (size_t i = 0; i < span.count; ++i) {
    const auto &lf = ctx.rootStruct->leaves[span.offset + i];
    unsigned msb = curHi - 1U;
    unsigned lsb = curHi - lf.width;
    curHi -= lf.width;
    out.push_back(makeSimpleAssignStmt(
        makeMemberRefExpr(ctx.varName, lf.flatName, st->lhsLoc), ctx.varName,
        FrontendLowerer::makeSliceOrBitExpr(
            FrontendLowerer::makeIdentExpr(ctx.cachedRhsWire, st->opLoc), msb,
            lsb, st->opLoc),
        st->isSync, st->loc));
  }
  return true;
}

bool emitStructVarLeafBitSliceWrite(
    StructVarWriteCtx &ctx, const LeafSpan &span, const AccessStep &st,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (span.count != 1) {
    ctx.low->diag().error(
        "E4031", "sema", st.loc,
        "cannot assign to bit-slice of composite struct value");
    return false;
  }
  SigType sliceTargetType{};
  if (!ctx.ensureRhsReady(sliceTargetType))
    return false;
  const auto &lf = ctx.rootStruct->leaves[span.offset];
  auto baseMem = makeMemberRefExpr(ctx.varName, lf.flatName, st.loc);
  auto i1 = ctx.low->lowerExpr(st.indexExpr, *ctx.env);
  auto lhsNode = std::make_unique<ExprAST>();
  lhsNode->kind =
      st.sliceLoExpr ? ExprAST::Kind::Slice : ExprAST::Kind::BitSelect;
  lhsNode->loc = st.loc;
  lhsNode->idx1Loc = st.loc;
  lhsNode->idx2Loc = st.loc;
  lhsNode->children.push_back(std::move(baseMem));
  lhsNode->children.push_back(std::move(i1.expr));
  if (st.sliceLoExpr) {
    lhsNode->children.push_back(
        ctx.low->lowerExpr(st.sliceLoExpr, *ctx.env).expr);
  }
  out.push_back(makeSimpleAssignStmt(
      std::move(lhsNode), ctx.varName,
      FrontendLowerer::makeIdentExpr(ctx.cachedRhsWire, ctx.origSt->opLoc),
      ctx.origSt->isSync, ctx.origSt->loc));
  return true;
}

bool emitStructVarChainWrite(StructVarWriteCtx &ctx, size_t stepIdx,
                               const LeafSpan &span,
                               std::vector<std::unique_ptr<StmtAST>> &out) {
  if (stepIdx >= ctx.steps->size())
    return emitStructVarLeafWrites(ctx, span, out);

  const AccessStep &st = (*ctx.steps)[stepIdx];
  if (!st.isMember)
    return emitStructVarLeafBitSliceWrite(ctx, span, st, out);

  if (span.type.kind != SigType::Kind::Struct ||
      !ctx.low->structs().count(span.type.typeName)) {
    ctx.low->diag().error("E4021", "sema", st.loc,
                          "member assignment on non-struct target");
    return false;
  }
  const auto &si = ctx.low->structs().at(span.type.typeName);
  const auto *fi = findStructField(si, st.memberName);
  if (!fi) {
    ctx.low->diag().error("E4021", "sema", st.loc,
                          "struct '" + si.name + "' has no member '" +
                              st.memberName + "'");
    return false;
  }
  if (fi->arrayCount == 0) {
    LeafSpan sub{span.offset + fi->leafOffset, fi->leafCount, fi->elemType};
    return emitStructVarChainWrite(ctx, stepIdx + 1, sub, out);
  }

  if (stepIdx + 1 >= ctx.steps->size() || (*ctx.steps)[stepIdx + 1].isMember ||
      (*ctx.steps)[stepIdx + 1].sliceLoExpr != nullptr) {
    ctx.low->diag().error("E4016", "sema", st.loc,
                          "struct member array '" + fi->name +
                              "' requires an element index");
    return false;
  }
  const AccessStep &idxSt = (*ctx.steps)[stepIdx + 1];
  size_t elemLeaves = fi->leafCount / fi->arrayCount;
  FeAPInt kv(256, 0);
  if (ctx.low->evalConstIntVal(idxSt.indexExpr, ctx.env->consts, kv, ctx.env)) {
    if (kv.isNegative() || kv.uge(FeAPInt(256, fi->arrayCount))) {
      ctx.low->diag().error("E4012", "sema", idxSt.loc,
                            "struct member array index out of bounds");
      return false;
    }
    auto k = static_cast<size_t>(kv.getZExtValue());
    LeafSpan sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    return emitStructVarChainWrite(ctx, stepIdx + 2, sub, out);
  }

  ctx.low->addReq("NSX-8.7-005");
  DynamicIdxWire dynIdx;
  if (!prepareDynamicIndexWire(*ctx.low, *ctx.env, idxSt.indexExpr, idxSt.loc,
                                 "NSX-8.7-005", dynIdx)) {
    return false;
  }
  auto anySt = std::make_unique<StmtAST>();
  anySt->kind = StmtAST::Kind::Any;
  anySt->loc = ctx.origSt->loc;
  for (unsigned k = 0; k < fi->arrayCount; ++k) {
    if (!indexFitsInWidth(k, dynIdx.width))
      continue;
    std::vector<std::unique_ptr<StmtAST>> brStmts;
    LeafSpan sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    if (!emitStructVarChainWrite(ctx, stepIdx + 2, sub, brStmts))
      return false;
    appendGuardedWriteBranch(*anySt, dynIdx, k, ctx.origSt->loc, brStmts);
  }
  if (!anySt->branches.empty())
    out.push_back(std::move(anySt));
  return true;
}

LoweredExprResult lowerCtrlArrayRead(
    FrontendLowerer &low, ModuleLoweringEnv &env, const std::string &name,
    const CtrlArrayInfo &cai, const std::vector<AccessStep> &steps,
    const SourceLoc &loc) {
  low.addReq("NSX-8.7-003");
  if (steps[0].isMember || steps[0].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", loc,
                     "control port array '" + name +
                         "' requires an element index",
                     "NSX-8.7-003");
    return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  FeAPInt kv(256, 0);
  if (!low.evalConstIntVal(steps[0].indexExpr, env.consts, kv, &env)) {
    low.diag().error("E4010", "sema", steps[0].loc,
                     "control port array index must be a compile-time integer",
                     "NSX-8.7-003");
    return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  if (kv.isNegative() || kv.uge(FeAPInt(256, cai.count))) {
    low.diag().error("E4012", "sema", steps[0].loc,
                     "control port array index out of bounds", "NSX-8.7-003");
    return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  std::string fnElem = cai.elemNames[static_cast<size_t>(kv.getZExtValue())];
  return applyStepsOnFlatValue(
      low, env,
      {FrontendLowerer::makeIdentExpr(fnElem, steps[0].loc),
       SigType{SigType::Kind::Bits, 1U, ""}},
      steps, 1);
}

LoweredExprResult lowerArrayReadChain(
    FrontendLowerer &low, ModuleLoweringEnv &env, const std::string &name,
    const ArrayInfo &arr, const std::vector<AccessStep> &steps,
    const SourceLoc &loc) {
  if (steps[0].isMember || steps[0].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", loc,
                     "array '" + name + "' requires an element index");
    return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  FeAPInt kv(256, 0);
  bool isConst = low.evalConstIntVal(steps[0].indexExpr, env.consts, kv, &env);
  if (arr.kind == ArrayInfo::Kind::IoPort && !isConst) {
    low.addReq("NSX-8.7-003");
    low.diag().error("E4010", "sema", steps[0].loc,
                     "I/O port array '" + name +
                         "' index must be a compile-time integer",
                     "NSX-8.7-003");
    return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  auto lowerElem = [&](unsigned k) -> LoweredExprResult {
    const std::string &elemName = arr.elemNames[k];
    bool isStructVar = (arr.kind == ArrayInfo::Kind::StructVarWire ||
                        arr.kind == ArrayInfo::Kind::StructVarReg);
    if (isStructVar && low.structs().count(arr.elemType.typeName) > 0) {
      if (steps.size() == 1) {
        return {FrontendLowerer::makeIdentExpr(elemName, steps[0].loc),
                arr.elemType};
      }
      const auto &si = low.structs().at(arr.elemType.typeName);
      StructVarSliceView view{elemName, &si, &steps, loc};
      LeafSpan span{0, si.leaves.size(), arr.elemType};
      return applyRemainingStepsOnStructVar(low, env, view, 1, span);
    }
    return applyStepsOnFlatValue(
        low, env,
        {FrontendLowerer::makeIdentExpr(elemName, steps[0].loc), arr.elemType},
        steps, 1);
  };
  if (isConst) {
    if (arr.kind == ArrayInfo::Kind::IoPort)
      low.addReq("NSX-8.7-003");
    if (kv.isNegative() || kv.uge(FeAPInt(256, arr.count))) {
      low.diag().error("E4012", "sema", steps[0].loc,
                       "array index out of bounds for '" + name + "'",
                       arr.kind == ArrayInfo::Kind::IoPort ? "NSX-8.7-003"
                                                             : "NSX-8.7-001");
      return {FrontendLowerer::makeIdentExpr("<invalid>", loc), {}};
    }
    return lowerElem(static_cast<unsigned>(kv.getZExtValue()));
  }
  auto lowIdx = low.lowerExpr(steps[0].indexExpr, env);
  std::vector<LoweredExprResult> elemExprs;
  elemExprs.reserve(arr.count);
  for (unsigned k = 0; k < arr.count; ++k)
    elemExprs.push_back(lowerElem(k));
  return buildDynamicReadMux(low, env, std::move(lowIdx), arr.count,
                               elemExprs, steps[0].loc);
}

std::unique_ptr<ExprAST> resolveChildInstanceRef(
    FrontendLowerer &low, ModuleLoweringEnv &env, const ExprAST *root,
    const std::vector<AccessStep> &steps, size_t &memberStepOut) {
  memberStepOut = 0;
  auto childRef = FrontendLowerer::makeIdentExpr(root->name, root->loc);
  if (!steps[0].isMember && steps[0].sliceLoExpr == nullptr &&
      steps.size() >= 2 && steps[1].isMember) {
    auto instIdx = low.lowerExpr(steps[0].indexExpr, env);
    auto bs = std::make_unique<ExprAST>();
    bs->kind = ExprAST::Kind::BitSelect;
    bs->loc = steps[0].loc;
    bs->idx1Loc = steps[0].loc;
    bs->children.push_back(std::move(childRef));
    bs->children.push_back(std::move(instIdx.expr));
    childRef = std::move(bs);
    memberStepOut = 1;
  }
  return childRef;
}

bool resolveChildPortArrayElem(FrontendLowerer &low,
                                 const ModuleLoweringEnv &env,
                                 const ArrayInfo &pai,
                                 const std::vector<AccessStep> &steps,
                                 size_t memberStep,
                                 std::string &elemNameOut) {
  const std::string &pName = steps[memberStep].memberName;
  low.addReq("NSX-8.7-003");
  if (memberStep + 1 >= steps.size() || steps[memberStep + 1].isMember ||
      steps[memberStep + 1].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", steps[memberStep].loc,
                     "child port array '" + pName +
                         "' requires a compile-time index",
                     "NSX-8.7-003");
    return false;
  }
  FeAPInt kv(256, 0);
  if (!low.evalConstIntVal(steps[memberStep + 1].indexExpr, env.consts, kv,
                           &env)) {
    low.diag().error("E4010", "sema", steps[memberStep + 1].loc,
                     "child port array index must be a compile-time integer",
                     "NSX-8.7-003");
    return false;
  }
  if (kv.isNegative() || kv.uge(FeAPInt(256, pai.count))) {
    low.diag().error("E4012", "sema", steps[memberStep + 1].loc,
                     "child port array index out of bounds", "NSX-8.7-003");
    return false;
  }
  elemNameOut = pai.elemNames[static_cast<size_t>(kv.getZExtValue())];
  return true;
}

bool tryLowerChildInstanceAccess(FrontendLowerer &low,
                                   ModuleLoweringEnv &env,
                                   const ExprAST *root,
                                   const DeclareInfo &dInfo,
                                   const std::vector<AccessStep> &steps,
                                   LoweredExprResult &out) {
  size_t memberStep = 0;
  auto childRef = resolveChildInstanceRef(low, env, root, steps, memberStep);
  if (memberStep >= steps.size() || !steps[memberStep].isMember)
    return false;
  const std::string &pName = steps[memberStep].memberName;
  auto pait = dInfo.portArrays.find(pName);
  if (pait != dInfo.portArrays.end()) {
    std::string elemName;
    if (!resolveChildPortArrayElem(low, env, pait->second, steps, memberStep,
                                     elemName)) {
      out = {FrontendLowerer::makeIdentExpr("<invalid>", root->loc), {}};
      return true;
    }
    auto ma = std::make_unique<ExprAST>();
    ma->kind = ExprAST::Kind::MemberAccess;
    ma->loc = steps[memberStep].loc;
    ma->name = std::move(elemName);
    ma->children.push_back(std::move(childRef));
    out = applyStepsOnFlatValue(
        low, env, {std::move(ma), pait->second.elemType}, steps,
        memberStep + 2);
    return true;
  }
  auto pit = dInfo.ports.find(pName);
  if (pit != dInfo.ports.end() && pit->second.kind == SigType::Kind::Struct &&
      memberStep + 1 < steps.size()) {
    auto ma = std::make_unique<ExprAST>();
    ma->kind = ExprAST::Kind::MemberAccess;
    ma->loc = steps[memberStep].loc;
    ma->name = pName;
    ma->children.push_back(std::move(childRef));
    out = applyStepsOnFlatValue(low, env, {std::move(ma), pit->second}, steps,
                                  memberStep + 1);
    return true;
  }
  return false;
}

struct AssignChainQuery {
  FrontendLowerer *low = nullptr;
  ModuleLoweringEnv *env = nullptr;
  const StmtAST *st = nullptr;
  const ExprAST *root = nullptr;
  const std::vector<AccessStep> *steps = nullptr;
};

struct ArrayElemWriteState {
  const AssignChainQuery *q = nullptr;
  const ArrayInfo *arr = nullptr;
  std::string cachedRhsWire;
  bool rhsEvaluated = false;
};

bool emitSingleArrayElemWrite(ArrayElemWriteState &ws, unsigned k,
                                std::vector<std::unique_ptr<StmtAST>> &dest) {
  FrontendLowerer &low = *ws.q->low;
  ModuleLoweringEnv &env = *ws.q->env;
  const StmtAST *st = ws.q->st;
  const auto &steps = *ws.q->steps;
  const ArrayInfo &arr = *ws.arr;
  const std::string &elemName = arr.elemNames[k];
  bool isStructVar = (arr.kind == ArrayInfo::Kind::StructVarWire ||
                      arr.kind == ArrayInfo::Kind::StructVarReg);
  if (isStructVar && low.structs().count(arr.elemType.typeName) > 0 &&
      steps.size() > 1) {
    const auto &si = low.structs().at(arr.elemType.typeName);
    StructVarWriteCtx ctx{&low,   &env, elemName,         &si,
                            &steps, st,   ws.cachedRhsWire, ws.rhsEvaluated};
    LeafSpan span{0, si.leaves.size(), arr.elemType};
    bool ok = emitStructVarChainWrite(ctx, 1, span, dest);
    ws.cachedRhsWire = ctx.cachedRhsWire;
    ws.rhsEvaluated = ctx.rhsEvaluated;
    return ok;
  }
  if (!ws.rhsEvaluated) {
    ws.rhsEvaluated = true;
    auto rhsRes = low.lowerExpr(st->rhs.get(), env);
    SigType expT = (steps.size() == 1) ? arr.elemType : SigType{};
    if (!low.checkTypeCompatibility(
            expT, rhsRes.type, st->opLoc,
            "in assignment to '" + ws.q->root->name + "'")) {
      return false;
    }
    unsigned rw = (steps.size() == 1) ? std::max(1U, arr.elemType.width)
                                      : std::max(1U, rhsRes.type.width);
    if (rhsRes.type.width == 0 && steps.size() == 1 && arr.elemType.width > 0) {
      FeAPInt cv(256, 0);
      if (low.evalConstIntVal(st->rhs.get(), env.consts, cv, &env))
        rhsRes.expr = FrontendLowerer::makeBitsLitExpr(rw, cv, st->opLoc);
      else
        rhsRes.expr = wrapWidthCast(std::move(rhsRes.expr), rw, st->opLoc);
    }
    ws.cachedRhsWire = low.bindExprToHelperWire(env, std::move(rhsRes.expr), rw,
                                                st->opLoc, "nsx_aw");
  }
  std::unique_ptr<ExprAST> lhsE =
      FrontendLowerer::makeIdentExpr(elemName, steps[0].loc);
  if (steps.size() > 1) {
    if (steps[1].isMember) {
      low.diag().error("E4021", "sema", steps[1].loc,
                       "cannot assign to member of flat port array element");
      return false;
    }
    auto i1 = low.lowerExpr(steps[1].indexExpr, env);
    auto sel = std::make_unique<ExprAST>();
    sel->kind =
        steps[1].sliceLoExpr ? ExprAST::Kind::Slice : ExprAST::Kind::BitSelect;
    sel->loc = steps[1].loc;
    sel->idx1Loc = steps[1].loc;
    sel->idx2Loc = steps[1].loc;
    sel->children.push_back(std::move(lhsE));
    sel->children.push_back(std::move(i1.expr));
    if (steps[1].sliceLoExpr)
      sel->children.push_back(low.lowerExpr(steps[1].sliceLoExpr, env).expr);
    lhsE = std::move(sel);
  }
  dest.push_back(makeSimpleAssignStmt(
      std::move(lhsE), elemName,
      FrontendLowerer::makeIdentExpr(ws.cachedRhsWire, st->opLoc), st->isSync,
      st->loc));
  return true;
}

bool lowerArrayAssignStmt(const AssignChainQuery &q,
                            const ArrayInfo &arr,
                            std::vector<std::unique_ptr<StmtAST>> &out) {
  FrontendLowerer &low = *q.low;
  ModuleLoweringEnv &env = *q.env;
  const StmtAST *st = q.st;
  const std::string &arrName = q.root->name;
  const auto &steps = *q.steps;
  if (steps[0].isMember || steps[0].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", st->lhsLoc,
                     "array '" + arrName + "' requires an element index");
    return true;
  }
  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);
  FeAPInt kv(256, 0);
  bool isConst = low.evalConstIntVal(steps[0].indexExpr, env.consts, kv, &env);
  if (arr.kind == ArrayInfo::Kind::IoPort && !isConst) {
    low.addReq("NSX-8.7-003");
    low.diag().error("E4010", "sema", steps[0].loc,
                     "I/O port array '" + arrName +
                         "' index must be a compile-time integer",
                     "NSX-8.7-003");
    std::swap(preBefore, env.pendingPreStmts);
    return true;
  }

  ArrayElemWriteState ws{&q, &arr, "", false};
  std::vector<std::unique_ptr<StmtAST>> coreStmts;
  if (isConst) {
    if (arr.kind == ArrayInfo::Kind::IoPort)
      low.addReq("NSX-8.7-003");
    if (kv.isNegative() || kv.uge(FeAPInt(256, arr.count))) {
      low.diag().error("E4012", "sema", steps[0].loc,
                       "array index out of bounds for '" + arrName + "'",
                       arr.kind == ArrayInfo::Kind::IoPort ? "NSX-8.7-003"
                                                             : "NSX-8.7-001");
      std::swap(preBefore, env.pendingPreStmts);
      return true;
    }
    if (!emitSingleArrayElemWrite(
            ws, static_cast<unsigned>(kv.getZExtValue()), coreStmts)) {
      std::swap(preBefore, env.pendingPreStmts);
      return true;
    }
    wrapPreAndCoreIntoOut(st->loc, env, preBefore, coreStmts, out);
    return true;
  }

  low.addReq("NSX-8.7-005");
  DynamicIdxWire dynIdx;
  if (!prepareDynamicIndexWire(low, env, steps[0].indexExpr, steps[0].loc,
                                 "NSX-8.7-005", dynIdx)) {
    std::swap(preBefore, env.pendingPreStmts);
    return true;
  }
  auto anySt = std::make_unique<StmtAST>();
  anySt->kind = StmtAST::Kind::Any;
  anySt->loc = st->loc;
  for (unsigned k = 0; k < arr.count; ++k) {
    if (!indexFitsInWidth(k, dynIdx.width))
      continue;
    std::vector<std::unique_ptr<StmtAST>> brStmts;
    if (!emitSingleArrayElemWrite(ws, k, brStmts)) {
      std::swap(preBefore, env.pendingPreStmts);
      return true;
    }
    appendGuardedWriteBranch(*anySt, dynIdx, k, st->loc, brStmts);
  }
  if (!anySt->branches.empty())
    coreStmts.push_back(std::move(anySt));
  wrapPreAndCoreIntoOut(st->loc, env, preBefore, coreStmts, out);
  return true;
}

bool tryLowerChildPortArrayWrite(const AssignChainQuery &q,
                                   const DeclareInfo &dInfo,
                                   std::vector<std::unique_ptr<StmtAST>> &out) {
  FrontendLowerer &low = *q.low;
  ModuleLoweringEnv &env = *q.env;
  const StmtAST *st = q.st;
  const ExprAST *root = q.root;
  const auto &steps = *q.steps;
  size_t memberStep = 0;
  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);
  auto childRef = resolveChildInstanceRef(low, env, root, steps, memberStep);
  if (memberStep >= steps.size() || !steps[memberStep].isMember) {
    std::swap(preBefore, env.pendingPreStmts);
    return false;
  }
  const std::string &pName = steps[memberStep].memberName;
  auto pait = dInfo.portArrays.find(pName);
  if (pait == dInfo.portArrays.end()) {
    std::swap(preBefore, env.pendingPreStmts);
    return false;
  }
  if (memberStep + 2 < steps.size()) {
    low.addReq("NSX-8.7-003");
    low.diag().error("E4016", "sema", steps[memberStep].loc,
                     "child port array '" + pName +
                         "' requires a single compile-time index",
                     "NSX-8.7-003");
    std::swap(preBefore, env.pendingPreStmts);
    return true;
  }
  std::string elemName;
  if (!resolveChildPortArrayElem(low, env, pait->second, steps, memberStep,
                                   elemName)) {
    std::swap(preBefore, env.pendingPreStmts);
    return true;
  }
  auto rhsRes = low.lowerExpr(st->rhs.get(), env);
  low.checkTypeCompatibility(pait->second.elemType, rhsRes.type, st->opLoc,
                             "in assignment to child port '" + pName + "'");
  auto ma = std::make_unique<ExprAST>();
  ma->kind = ExprAST::Kind::MemberAccess;
  ma->loc = steps[memberStep].loc;
  ma->name = std::move(elemName);
  ma->children.push_back(std::move(childRef));
  std::vector<std::unique_ptr<StmtAST>> core;
  core.push_back(makeSimpleAssignStmt(
      std::move(ma), root->name, std::move(rhsRes.expr), st->isSync, st->loc));
  wrapPreAndCoreIntoOut(st->loc, env, preBefore, core, out);
  return true;
}

const StructInfo *lookupStructRoot(const FrontendLowerer &low,
                                       const ModuleLoweringEnv &env,
                                       const std::string &name,
                                       SigType &sigTypeOut,
                                       bool &isIoPortOut) {
  auto sigIt = env.sigs.find(name);
  if (sigIt == env.sigs.end() || sigIt->second.kind != SigType::Kind::Struct)
    return nullptr;
  auto stIt = low.structs().find(sigIt->second.typeName);
  if (stIt == low.structs().end())
    return nullptr;
  sigTypeOut = sigIt->second;
  auto dIt = low.declares().find(env.moduleName);
  isIoPortOut =
      (dIt != low.declares().end() && dIt->second.ports.count(name) > 0);
  return &stIt->second;
}

bool tryLowerBindingOrConstStructAccess(
    FrontendLowerer &low, ModuleLoweringEnv &env, const ExprAST *root,
    const std::vector<AccessStep> &steps, LoweredExprResult &out,
    bool &handledOut) {
  handledOut = false;
  if (auto lbIt = env.inlineLocalBindings.find(root->name);
      lbIt != env.inlineLocalBindings.end()) {
    handledOut = true;
    if (lbIt->second.type.kind != SigType::Kind::Struct)
      return false;
    out = applyStepsOnFlatValue(
        low, env,
        {FrontendLowerer::cloneExprBasic(lbIt->second.expr.get()),
         lbIt->second.type},
        steps, 0);
    return true;
  }
  auto cstIt = env.consts.find(root->name);
  if (cstIt == env.consts.end() || cstIt->second.structType.empty())
    return false;
  handledOut = true;
  low.addReq("NSX-8.2-001");
  if (cstIt->second.isInheritedFromDeclare)
    low.addReq("NSX-8.2-002");
  const auto &cv = cstIt->second;
  out = applyStepsOnFlatValue(
      low, env,
      {FrontendLowerer::makeBitsLitExpr(cv.width, cv.intVal, root->loc),
       SigType{SigType::Kind::Struct, cv.width, cv.structType}},
      steps, 0);
  return true;
}

} // namespace

// @req NSX-8.6-002
// @req NSX-8.6-003
// @req NSX-8.7-003
// @req NSX-8.7-004
bool FrontendLowerer::tryLowerComplexAccessExpr(const ExprAST *e,
                                                   ModuleLoweringEnv &env,
                                                   LoweredExprResult &out) {
  const ExprAST *root = nullptr;
  std::vector<AccessStep> steps;
  if (!collectPostfixChain(e, root, steps) || !root)
    return false;

  if (root->kind != ExprAST::Kind::Ident) {
    if (!steps[0].isMember)
      return false;
    auto baseRes = lowerExpr(root, env);
    if (baseRes.type.kind != SigType::Kind::Struct)
      return false;
    out = applyStepsOnFlatValue(*this, env, std::move(baseRes), steps, 0);
    return true;
  }

  bool bindingHandled = false;
  bool bindingOk = tryLowerBindingOrConstStructAccess(
      *this, env, root, steps, out, bindingHandled);
  if (bindingHandled)
    return bindingOk;
  if (auto cait = env.ctrlArrays.find(root->name); cait != env.ctrlArrays.end()) {
    out = lowerCtrlArrayRead(*this, env, root->name, cait->second, steps,
                               e->loc);
    return true;
  }
  if (auto ait = env.arrays.find(root->name); ait != env.arrays.end()) {
    out = lowerArrayReadChain(*this, env, root->name, ait->second, steps,
                                e->loc);
    return true;
  }
  if (auto mit = env.mems.find(root->name); mit != env.mems.end()) {
    if (steps[0].isMember || steps[0].sliceLoExpr != nullptr)
      return false;
    auto addrRes = lowerExpr(steps[0].indexExpr, env);
    auto mr = std::make_unique<ExprAST>();
    mr->kind = ExprAST::Kind::BitSelect;
    mr->loc = steps[0].loc;
    mr->idx1Loc = steps[0].loc;
    mr->children.push_back(makeIdentExpr(root->name, root->loc));
    mr->children.push_back(std::move(addrRes.expr));
    out = applyStepsOnFlatValue(
        *this, env, {std::move(mr), mit->second.wordType}, steps, 1);
    return true;
  }
  if (auto cit = env.childModules.find(root->name);
      cit != env.childModules.end()) {
    auto dit = declares_.find(cit->second);
    if (dit != declares_.end() &&
        tryLowerChildInstanceAccess(*this, env, root, dit->second, steps,
                                      out)) {
      return true;
    }
  }
  SigType sigT;
  bool isIoPort = false;
  const StructInfo *si =
      lookupStructRoot(*this, env, root->name, sigT, isIoPort);
  if (!si)
    return false;
  if (isIoPort || env.flatStructVars.count(root->name) > 0) {
    out = applyStepsOnFlatValue(
        *this, env, {makeIdentExpr(root->name, root->loc), sigT}, steps, 0);
    return true;
  }
  StructVarSliceView view{root->name, si, &steps, e->loc};
  LeafSpan span{0, si->leaves.size(), sigT};
  out = applyRemainingStepsOnStructVar(*this, env, view, 0, span);
  return true;
}

// @req NSX-8.6-002
// @req NSX-8.6-003
// @req NSX-8.7-003
// @req NSX-8.7-005
bool FrontendLowerer::tryLowerComplexAssignStmt(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (st->isLhsUnpack || !st->lhsExpr)
    return false;
  const ExprAST *root = nullptr;
  std::vector<AccessStep> steps;
  if (!collectPostfixChain(st->lhsExpr.get(), root, steps) || !root ||
      root->kind != ExprAST::Kind::Ident) {
    return false;
  }

  AssignChainQuery q{this, &env, st, root, &steps};
  if (auto ait = env.arrays.find(root->name); ait != env.arrays.end())
    return lowerArrayAssignStmt(q, ait->second, out);
  if (auto mit = env.mems.find(root->name);
      mit != env.mems.end() && steps.size() == 1 && !steps[0].isMember &&
      steps[0].sliceLoExpr == nullptr) {
    addReq("NSX-8.6-003");
    std::vector<std::unique_ptr<StmtAST>> preBefore;
    std::swap(preBefore, env.pendingPreStmts);
    auto addrRes = lowerExpr(steps[0].indexExpr, env);
    auto rhsRes = lowerExpr(st->rhs.get(), env);
    checkTypeCompatibility(mit->second.wordType, rhsRes.type, st->opLoc,
                           "in memory write to '" + root->name + "'");
    auto lhsSel = std::make_unique<ExprAST>();
    lhsSel->kind = ExprAST::Kind::BitSelect;
    lhsSel->loc = steps[0].loc;
    lhsSel->idx1Loc = steps[0].loc;
    lhsSel->children.push_back(makeIdentExpr(root->name, root->loc));
    lhsSel->children.push_back(std::move(addrRes.expr));
    auto asn = makeSimpleAssignStmt(std::move(lhsSel), root->name,
                                      std::move(rhsRes.expr), st->isSync,
                                      st->loc);
    asn->lhsHasSingleIndex = true;
    std::vector<std::unique_ptr<StmtAST>> core;
    core.push_back(std::move(asn));
    wrapPreAndCoreIntoOut(st->loc, env, preBefore, core, out);
    return true;
  }
  if (auto cit = env.childModules.find(root->name);
      cit != env.childModules.end()) {
    auto dit = declares_.find(cit->second);
    if (dit != declares_.end() &&
        tryLowerChildPortArrayWrite(q, dit->second, out)) {
      return true;
    }
  }
  SigType sigT;
  bool isIoPort = false;
  const StructInfo *si =
      lookupStructRoot(*this, env, root->name, sigT, isIoPort);
  if (!si)
    return false;
  if (isIoPort) {
    diag_.error("E4031", "sema", st->lhsLoc,
                "cannot assign to individual member of struct I/O port '" +
                    root->name + "' (assign a whole '" + sigT.typeName +
                    "' value)");
    return true;
  }
  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);
  StructVarWriteCtx ctx{this, &env, root->name, si, &steps, st, "", false};
  LeafSpan span{0, si->leaves.size(), sigT};
  std::vector<std::unique_ptr<StmtAST>> coreStmts;
  if (emitStructVarChainWrite(ctx, 0, span, coreStmts))
    wrapPreAndCoreIntoOut(st->loc, env, preBefore, coreStmts, out);
  else
    std::swap(preBefore, env.pendingPreStmts);
  return true;
}

} // namespace nsx::fe::lowering_detail
