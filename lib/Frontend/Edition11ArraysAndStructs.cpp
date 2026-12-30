// SPDX-License-Identifier: Apache-2.0
#include "Edition11Internal.h"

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

namespace nsx::fe::ed11_detail {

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
    clean = "nsx11_" + clean;
  return clean;
}

struct AccessStep11 {
  bool isMember = false;
  std::string memberName;
  const ExprAST *indexExpr = nullptr;
  const ExprAST *sliceLoExpr = nullptr;
  SourceLoc loc;
};

bool collectPostfixChain11(const ExprAST *e, const ExprAST *&rootOut,
                           std::vector<AccessStep11> &stepsOut) {
  std::vector<AccessStep11> rev;
  const ExprAST *cur = e;
  while (cur) {
    if (cur->kind == ExprAST::Kind::MemberAccess && !cur->children.empty()) {
      rev.push_back(
          AccessStep11{true, cur->name, nullptr, nullptr, cur->loc});
      cur = cur->children[0].get();
    } else if (cur->kind == ExprAST::Kind::BitSelect &&
               cur->children.size() == 2) {
      rev.push_back(AccessStep11{false, "", cur->children[1].get(), nullptr,
                                 cur->loc});
      cur = cur->children[0].get();
    } else if (cur->kind == ExprAST::Kind::Slice && cur->children.size() == 3) {
      rev.push_back(AccessStep11{false, "", cur->children[1].get(),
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

const StructFieldInfo11 *findStructField11(const StructInfo11 &si,
                                           const std::string &fname) {
  for (const auto &f : si.fields) {
    if (f.name == fname)
      return &f;
  }
  return nullptr;
}

std::unique_ptr<ExprAST> makeMemberRefExpr11(const std::string &varName,
                                             const std::string &leafName,
                                             const SourceLoc &loc) {
  auto ma = std::make_unique<ExprAST>();
  ma->kind = ExprAST::Kind::MemberAccess;
  ma->loc = loc;
  ma->name = leafName;
  ma->children.push_back(Edition11Lowerer::makeIdentExpr(varName, loc));
  return ma;
}

std::unique_ptr<ExprAST> makeEqConstCond11(const std::string &idxWire,
                                           unsigned idxWidth, uint64_t val,
                                           const SourceLoc &loc) {
  auto eq = std::make_unique<ExprAST>();
  eq->kind = ExprAST::Kind::Binary;
  eq->binaryOp = BinaryOpKind::Eq;
  eq->loc = loc;
  eq->children.push_back(Edition11Lowerer::makeIdentExpr(idxWire, loc));
  eq->children.push_back(
      Edition11Lowerer::makeBitsLitExpr(idxWidth, FeAPInt(idxWidth, val), loc));
  return eq;
}

bool indexFitsInWidth11(uint64_t k, unsigned idxWidth) {
  if (idxWidth == 0 || idxWidth >= 63U)
    return true;
  return k < (uint64_t{1} << idxWidth);
}

std::unique_ptr<ExprAST> wrapWidthCast11(std::unique_ptr<ExprAST> inner,
                                         unsigned width, const SourceLoc &loc) {
  auto wc = std::make_unique<ExprAST>();
  wc->kind = ExprAST::Kind::WidthCast;
  wc->loc = loc;
  wc->castWidth = width;
  wc->children.push_back(std::move(inner));
  return wc;
}

void wrapPreAndCoreIntoOut11(const SourceLoc &loc, ModuleLoweringEnv11 &env,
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

struct DynamicIdxWire11 {
  std::string wireName;
  unsigned width = 0;
  SourceLoc loc;
};

bool prepareDynamicIndexWire11(Edition11Lowerer &low, ModuleLoweringEnv11 &env,
                               const ExprAST *idxExpr, const SourceLoc &loc,
                               const char *reqTag, DynamicIdxWire11 &outIdx) {
  auto lowIdx = low.lowerExpr(idxExpr, env);
  if (lowIdx.type.kind == SigType11::Kind::Enum ||
      lowIdx.type.kind == SigType11::Kind::Struct) {
    low.diag().error("E4031", "sema", loc,
                     "array index must be an integer or bit-vector expression",
                     reqTag);
    return false;
  }
  outIdx.width = (lowIdx.type.width > 0) ? lowIdx.type.width : 32U;
  outIdx.loc = loc;
  if (lowIdx.type.width == 0)
    lowIdx.expr = wrapWidthCast11(std::move(lowIdx.expr), outIdx.width, loc);
  outIdx.wireName = low.bindExprToHelperWire(env, std::move(lowIdx.expr),
                                             outIdx.width, loc, "nsx11_ai");
  return true;
}

void appendGuardedWriteBranch11(StmtAST &anySt, const DynamicIdxWire11 &idx,
                                unsigned k, const SourceLoc &blkLoc,
                                std::vector<std::unique_ptr<StmtAST>> &brStmts) {
  if (brStmts.empty())
    return;
  GuardedBranchAST gb;
  gb.loc = idx.loc;
  gb.cond = makeEqConstCond11(idx.wireName, idx.width, k, idx.loc);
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
std::string mangleNsl11Ident(const std::string &base, const std::string &suffix,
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
Edition11Lowerer::makeSliceOrBitExpr(std::unique_ptr<ExprAST> base,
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

std::string Edition11Lowerer::bindExprToHelperWire(
    ModuleLoweringEnv11 &env, std::unique_ptr<ExprAST> expr, unsigned width,
    const SourceLoc &loc, const char *stem) {
  if (expr && expr->kind == ExprAST::Kind::Ident)
    return expr->name;
  std::string wName = allocateHelperWire(env, stem, std::max(1U, width), loc);
  env.pendingPreStmts.push_back(makeSimpleAssignStmt11(
      makeIdentExpr(wName, loc), wName, std::move(expr), /*isSync=*/false,
      loc));
  return wName;
}

bool Edition11Lowerer::resolveNamedValueType11(const std::string &typeName,
                                               const SourceLoc &loc,
                                               SigType11 &outType,
                                               const char *reqTag) {
  auto eit = enums_.find(typeName);
  if (eit != enums_.end()) {
    addReq("NSX-8.3-005");
    outType = SigType11{SigType11::Kind::Enum, eit->second.width, typeName};
    return true;
  }
  auto sit = structs_.find(typeName);
  if (sit != structs_.end()) {
    addReq(reqTag);
    outType =
        SigType11{SigType11::Kind::Struct, sit->second.totalWidth, typeName};
    return true;
  }
  addReq(reqTag);
  diag_.error("E4021", "sema", loc, "unknown type '" + typeName + "'", reqTag);
  return false;
}

bool Edition11Lowerer::resolveTypeSpec11(
    const TypeSpec11AST &ts,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    SigType11 &outType, const ModuleLoweringEnv11 *modEnv) {
  if (ts.isInteger) {
    outType = SigType11{SigType11::Kind::UnsizedInt, 0, ""};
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
    outType = SigType11{SigType11::Kind::Bits,
                        static_cast<unsigned>(wv.getZExtValue()), ""};
    return true;
  }
  return resolveNamedValueType11(ts.typeName, ts.loc, outType, "NSX-8.6-002");
}

void Edition11Lowerer::finalizeStructLayout11(StructInfo11 &sInfo) {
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

void emitFlattenedLeafMember11(
    const std::unordered_map<std::string, StructInfo11> &structs,
    const StructMemberAST &m, const SigType11 &elemType,
    const std::string &prefix, std::unordered_set<std::string> &usedLeafNames,
    StructDefAST &outSd) {
  if (elemType.kind == SigType11::Kind::Struct) {
    const auto &subInfo = structs.at(elemType.typeName);
    for (const auto &subLf : subInfo.leaves) {
      std::string flat =
          mangleNsl11Ident(prefix, subLf.flatName, &usedLeafNames);
      StructMemberAST om;
      om.name = flat;
      om.loc = m.loc;
      om.widthLoc = m.loc;
      if (subLf.width != 1U)
        om.widthExpr = Edition11Lowerer::makeUIntLitExpr(subLf.width, m.loc);
      outSd.members.push_back(std::move(om));
    }
    return;
  }
  std::string flat = mangleNsl11Ident(prefix, "", &usedLeafNames);
  StructMemberAST om;
  om.name = flat;
  om.loc = m.loc;
  om.widthLoc = m.widthLoc.file.empty() ? m.loc : m.widthLoc;
  if (elemType.width != 1U)
    om.widthExpr = Edition11Lowerer::makeUIntLitExpr(elemType.width, om.widthLoc);
  outSd.members.push_back(std::move(om));
}

bool constFieldMatchesExpectedType11(const StructFieldInfo11 &f,
                                     const ConstValue11 &fv) {
  if (fv.isReal)
    return false;
  SigType11 expT = (f.arrayCount == 0)
                       ? f.elemType
                       : SigType11{SigType11::Kind::Bits, f.width, ""};
  if (expT.kind == SigType11::Kind::Enum)
    return fv.enumType == expT.typeName;
  if (expT.kind == SigType11::Kind::Struct)
    return fv.structType == expT.typeName;
  if (!fv.enumType.empty() || !fv.structType.empty())
    return false;
  if (fv.isSized)
    return fv.width == f.width;
  return !fv.intVal.isNegative() && fv.intVal.getActiveBits() <= f.width;
}

OptVal11<uint64_t> lookupIdentWidthOf11(
    const std::string &name,
    const std::unordered_map<std::string, EnumInfo11> &enums,
    const std::unordered_map<std::string, StructInfo11> &structs,
    const ModuleLoweringEnv11 *modEnv) {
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
void Edition11Lowerer::appendFlattenedStructMember11(
    const StructMemberAST &m,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
    StructInfo11 &sInfo) {
  if (findStructField11(sInfo, m.name) != nullptr) {
    diag_.error("E4020", "sema", m.loc,
                "duplicate member '" + m.name + "' in struct '" + sInfo.name +
                    "'");
    return;
  }
  SigType11 elemType{SigType11::Kind::Bits, 1U, ""};
  if (!m.typeName.empty()) {
    if (m.typeName == sInfo.name) {
      addReq("NSX-8.6-001");
      diag_.error("E4021", "sema", m.typeLoc,
                  "recursive struct member type '" + m.typeName + "'",
                  "NSX-8.6-001");
      return;
    }
    if (!resolveNamedValueType11(m.typeName, m.typeLoc, elemType,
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
    emitFlattenedLeafMember11(structs_, m, elemType, m.name, usedLeafNames,
                              outSd);
  } else {
    for (unsigned k = 0; k < copies; ++k) {
      emitFlattenedLeafMember11(
          structs_, m, elemType,
          mangleNsl11Ident(m.name, std::to_string(k), nullptr), usedLeafNames,
          outSd);
    }
  }
  for (size_t idx = outStart; idx < outSd.members.size(); ++idx) {
    const auto &om = outSd.members[idx];
    unsigned lw = om.widthExpr ? static_cast<unsigned>(
                                     std::stoul(om.widthExpr->uintText))
                               : 1U;
    sInfo.leaves.push_back(StructLeafInfo11{om.name, lw, 0, 0});
  }

  StructFieldInfo11 fi;
  fi.name = m.name;
  fi.elemType = elemType;
  fi.arrayCount = arrCount;
  fi.width = elemType.width * copies;
  fi.enumType =
      (elemType.kind == SigType11::Kind::Enum) ? elemType.typeName : "";
  fi.leafOffset = leafStart;
  fi.leafCount = sInfo.leaves.size() - leafStart;
  sInfo.totalWidth += fi.width;
  sInfo.fields.push_back(std::move(fi));
}

// @req NSX-8.6-005
// @req NSX-8.6-006
OptVal11<ConstValue11> Edition11Lowerer::evalConstTypeQuery(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    const ModuleLoweringEnv11 *modEnv) {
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
    ConstValue11 cv;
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
    ConstValue11 cv;
    cv.intVal = wv;
    return cv;
  }
  if (arg->kind == ExprAST::Kind::Ident) {
    if (auto w = lookupIdentWidthOf11(arg->name, enums_, structs_, modEnv)) {
      ConstValue11 cv;
      cv.intVal = FeAPInt(256, *w);
      return cv;
    }
  }
  auto sub = evalConstExpr(arg, constEnv, modEnv);
  if (sub && sub->isSized && sub->width > 0) {
    ConstValue11 cv;
    cv.intVal = FeAPInt(256, sub->width);
    return cv;
  }
  return {};
}

// @req NSX-8.6-005
// @req NSX-8.6-006
LoweredExprResult11 Edition11Lowerer::lowerTypeQueryExpr11(
    const ExprAST *e, ModuleLoweringEnv11 &env) {
  if (auto cv = evalConstTypeQuery(e, env.consts, &env)) {
    return {makeUIntLitExpr(cv->intVal.getZExtValue(), e->loc),
            SigType11{SigType11::Kind::UnsizedInt, 0, ""}};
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
              SigType11{SigType11::Kind::UnsizedInt, 0, ""}};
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
OptVal11<ConstValue11> Edition11Lowerer::evalConstStructLit(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    const ModuleLoweringEnv11 *modEnv) {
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
    if (!fv || !constFieldMatchesExpectedType11(f, *fv))
      return {};
    packed = (packed << f.width) |
             fv->intVal.zextOrTrunc(f.width).zextOrTrunc(packed.getBitWidth());
  }
  ConstValue11 res;
  res.isSized = true;
  res.width = sInfo.totalWidth;
  res.intVal = packed.zextOrTrunc(256);
  res.structType = sInfo.name;
  return res;
}

namespace {

bool lowerOneStructLitFieldExpr11(Edition11Lowerer &low,
                                  ModuleLoweringEnv11 &env,
                                  const std::string &structName,
                                  const StructFieldInfo11 &f,
                                  const CallArgAST &ca,
                                  std::unique_ptr<ExprAST> &elemOut) {
  SigType11 expT = (f.arrayCount == 0)
                       ? f.elemType
                       : SigType11{SigType11::Kind::Bits, f.width, ""};
  auto lv = low.lowerExpr(ca.expr.get(), env);
  std::string ctxMsg = "in field '";
  ctxMsg.append(f.name).append("' of '").append(structName).append("'");
  if (!low.checkTypeCompatibility(expT, lv.type, ca.loc, ctxMsg))
    return false;
  if (expT.kind != SigType11::Kind::Bits) {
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
    elemOut = Edition11Lowerer::makeBitsLitExpr(f.width, cv, ca.loc);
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
                ? wrapWidthCast11(std::move(lv.expr), f.width, ca.loc)
                : std::move(lv.expr);
  return true;
}

} // namespace

// @req NSX-8.6-004
LoweredExprResult11 Edition11Lowerer::lowerStructLitExpr11(
    const ExprAST *e, ModuleLoweringEnv11 &env) {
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
    if (findStructField11(sInfo, ca.paramName) == nullptr ||
        !argMap.emplace(ca.paramName, &ca).second) {
      std::string msg = (findStructField11(sInfo, ca.paramName) == nullptr)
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
    if (!lowerOneStructLitFieldExpr11(*this, env, sInfo.name, f, *ait->second,
                                      elem)) {
      return {makeIdentExpr("<invalid>", e->loc), {}};
    }
    elems.push_back(std::move(elem));
  }

  SigType11 resType{SigType11::Kind::Struct, sInfo.totalWidth, sInfo.name};
  if (elems.size() == 1)
    return {std::move(elems[0]), resType};
  auto cat = std::make_unique<ExprAST>();
  cat->kind = ExprAST::Kind::Concat;
  cat->loc = e->loc;
  cat->children = std::move(elems);
  return {std::move(cat), resType};
}

LoweredExprResult11 Edition11Lowerer::lowerOneFieldShorthandStructLit11(
    const std::string &structName, const ExprAST *fieldIdent,
    const SourceLoc &loc, ModuleLoweringEnv11 &env) {
  ExprAST synth;
  synth.kind = ExprAST::Kind::StructLit;
  synth.name = structName;
  synth.loc = loc;
  CallArgAST fa;
  fa.paramName = fieldIdent->name;
  fa.loc = fieldIdent->loc;
  fa.expr = cloneExprBasic(fieldIdent);
  synth.callArgs.push_back(std::move(fa));
  return lowerStructLitExpr11(&synth, env);
}

// @req NSX-8.7-002
void Edition11Lowerer::expandControlPortDecl11(
    const ControlPortDeclAST &cp,
    const std::unordered_map<std::string, ConstValue11> &cEnv,
    DeclareAST &outDecl, DeclareInfo11 &dInfo) {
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

  CtrlArrayInfo11 cai;
  cai.count = count;
  cai.baseParamNames = cp.paramNames;
  cai.baseReturnName = cp.returnName;
  dInfo.ctrlKinds[cp.name] = cp.kind;
  for (unsigned k = 0; k < count; ++k) {
    std::string elemFn =
        mangleNsl11Ident(cp.name, std::to_string(k), &dInfo.usedDeclNames);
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
void Edition11Lowerer::expandSelfControlPortDecl11(
    const ControlPortDeclAST &cp, ModuleLoweringEnv11 &env,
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
    env.sigs[cp.name] = SigType11{SigType11::Kind::Bits, 1U, ""};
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
           (ait->second.kind == ArrayInfo11::Kind::InternalWire ||
            ait->second.kind == ArrayInfo11::Kind::StructVarWire);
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

  CtrlArrayInfo11 cai;
  cai.count = count;
  cai.baseParamNames = cp.paramNames;
  cai.baseReturnName = cp.returnName;
  for (unsigned k = 0; k < count; ++k) {
    std::string elemFn =
        mangleNsl11Ident(cp.name, std::to_string(k), &env.usedNames);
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
    env.sigs[elemFn] = SigType11{SigType11::Kind::Bits, 1U, ""};
    outFuncSelfs.push_back(std::move(ecp));
  }
  env.ctrlArrays[cp.name] = std::move(cai);
}

// @req NSX-8.7-003
bool Edition11Lowerer::resolveFuncBodyTarget11(
    const StmtAST *st, ModuleLoweringEnv11 &env,
    std::string &resolvedFuncNameOut) {
  resolvedFuncNameOut = st->funcName;
  const std::unordered_map<std::string, CtrlArrayInfo11> *ctrlMap =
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

std::unique_ptr<StmtAST> buildScalarTypedDeclStmt11(
    const StructVarDeclAST &svd, const SigType11 &elemType,
    const SourceLoc &loc, const std::string &elemName,
    const StructVarItemAST &v, const ExprAST *initTemplate) {
  auto dst = std::make_unique<StmtAST>();
  dst->kind = StmtAST::Kind::Decl;
  dst->loc = loc;
  if (elemType.kind == SigType11::Kind::Struct) {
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
      nv.initExpr = Edition11Lowerer::cloneExprBasic(initTemplate);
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
      rd.initExpr = Edition11Lowerer::cloneExprBasic(initTemplate);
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

ArrayInfo11::Kind classifyInternalArrayKind11(const SigType11 &elemType,
                                              bool isReg) {
  if (elemType.kind == SigType11::Kind::Struct) {
    return isReg ? ArrayInfo11::Kind::StructVarReg
                 : ArrayInfo11::Kind::StructVarWire;
  }
  return isReg ? ArrayInfo11::Kind::InternalReg
               : ArrayInfo11::Kind::InternalWire;
}

} // namespace

// @req NSX-8.7-001
bool Edition11Lowerer::tryExpandTypedArrayVarDecl11(
    const StructVarDeclAST &svd, const SigType11 &elemType,
    const SourceLoc &loc, ModuleLoweringEnv11 &env,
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
    if (v.hasInit && v.initExpr) {
      auto lowInit = lowerExpr(v.initExpr.get(), env);
      std::string ctxMsg = "in initializer of '";
      ctxMsg.append(v.name).append("'");
      checkTypeCompatibility(elemType, lowInit.type, v.initLoc, ctxMsg);
      auto constInit = evalConstExpr(v.initExpr.get(), env.consts, &env);
      initTpl = constInit ? makeBitsLitExpr(elemType.width, constInit->intVal,
                                            v.initLoc)
                          : std::move(lowInit.expr);
    }
    if (!v.countExpr) {
      env.sigs[v.name] = elemType;
      out.push_back(buildScalarTypedDeclStmt11(svd, elemType, loc, v.name, v,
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
    ArrayInfo11 ai;
    ai.kind = classifyInternalArrayKind11(elemType, svd.isReg);
    ai.elemType = elemType;
    ai.count = cnt;
    for (unsigned k = 0; k < cnt; ++k) {
      std::string elemName =
          mangleNsl11Ident(v.name, std::to_string(k), &env.usedNames);
      ai.elemNames.push_back(elemName);
      env.sigs[elemName] = elemType;
      out.push_back(buildScalarTypedDeclStmt11(svd, elemType, loc, elemName, v,
                                               initTpl.get()));
    }
    env.arrays[v.name] = std::move(ai);
  }
  return true;
}

namespace {

LoweredExprResult11 buildDynamicReadMux11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env,
    LoweredExprResult11 loweredIdx, unsigned count,
    std::vector<LoweredExprResult11> &elemExprs, const SourceLoc &loc) {
  low.addReq("NSX-8.7-004");
  if (loweredIdx.type.kind == SigType11::Kind::Enum ||
      loweredIdx.type.kind == SigType11::Kind::Struct) {
    low.diag().error("E4031", "sema", loc,
                     "array index must be an integer or bit-vector expression",
                     "NSX-8.7-004");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  SigType11 elemType = elemExprs.front().type;
  unsigned elemW = std::max(1U, elemType.width);
  unsigned idxW = (loweredIdx.type.width > 0) ? loweredIdx.type.width : 32U;
  if (loweredIdx.type.width == 0)
    loweredIdx.expr = wrapWidthCast11(std::move(loweredIdx.expr), idxW, loc);

  if (!env.allowHoistMatchStmts) {
    std::string idxName;
    if (loweredIdx.expr->kind == ExprAST::Kind::Ident)
      idxName = loweredIdx.expr->name;
    std::unique_ptr<ExprAST> acc = std::move(elemExprs.back().expr);
    for (unsigned rev = count - 1U; rev > 0; --rev) {
      unsigned k = rev - 1U;
      if (!indexFitsInWidth11(k, idxW))
        continue;
      auto eq = std::make_unique<ExprAST>();
      eq->kind = ExprAST::Kind::Binary;
      eq->binaryOp = BinaryOpKind::Eq;
      eq->loc = loc;
      eq->children.push_back(
          !idxName.empty()
              ? Edition11Lowerer::makeIdentExpr(idxName, loc)
              : Edition11Lowerer::cloneExprBasic(loweredIdx.expr.get()));
      eq->children.push_back(
          Edition11Lowerer::makeBitsLitExpr(idxW, FeAPInt(idxW, k), loc));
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
      env, std::move(loweredIdx.expr), idxW, loc, "nsx11_ai");
  std::string resWName = low.allocateHelperWire(env, "nsx11_ar", elemW, loc);
  auto anySt = std::make_unique<StmtAST>();
  anySt->kind = StmtAST::Kind::Any;
  anySt->loc = loc;
  for (unsigned k = 0; k < count; ++k) {
    if (!indexFitsInWidth11(k, idxW))
      continue;
    GuardedBranchAST gb;
    gb.loc = loc;
    gb.cond = makeEqConstCond11(idxWName, idxW, k, loc);
    gb.body = makeSimpleAssignStmt11(
        Edition11Lowerer::makeIdentExpr(resWName, loc), resWName,
        std::move(elemExprs[k].expr), /*isSync=*/false, loc);
    anySt->branches.push_back(std::move(gb));
  }
  if (!anySt->branches.empty())
    env.pendingPreStmts.push_back(std::move(anySt));
  return {Edition11Lowerer::makeIdentExpr(resWName, loc), elemType};
}

LoweredExprResult11 lowerBitSelectOrSliceOnValue11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env, LoweredExprResult11 cur,
    const AccessStep11 &st) {
  if (cur.type.kind == SigType11::Kind::Enum ||
      cur.type.kind == SigType11::Kind::Struct) {
    low.addReq("NSX-8.3-006");
    low.diag().error("E4031", "sema", st.loc,
                     "cannot index or slice '" + cur.type.typeName +
                         "' without explicit width cast",
                     "NSX-8.3-006");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  auto i1 = low.lowerExpr(st.indexExpr, env);
  if (!st.sliceLoExpr) {
    auto bs = std::make_unique<ExprAST>();
    bs->kind = ExprAST::Kind::BitSelect;
    bs->loc = st.loc;
    bs->idx1Loc = st.loc;
    bs->children.push_back(std::move(cur.expr));
    bs->children.push_back(std::move(i1.expr));
    return {std::move(bs), SigType11{SigType11::Kind::Bits, 1U, ""}};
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
  return {std::move(sl), SigType11{SigType11::Kind::Bits, sw, ""}};
}

struct StructVarSliceView11 {
  std::string varName;
  const StructInfo11 *rootStruct = nullptr;
  const std::vector<AccessStep11> *steps = nullptr;
  SourceLoc wholeLoc;
};

struct LeafSpan11 {
  size_t offset = 0;
  size_t count = 0;
  SigType11 type;
};

LoweredExprResult11 buildStructVarLeavesConcat11(
    const StructVarSliceView11 &view, const LeafSpan11 &span,
    const SourceLoc &loc) {
  if (span.count == 1) {
    return {makeMemberRefExpr11(
                view.varName, view.rootStruct->leaves[span.offset].flatName,
                loc),
            span.type};
  }
  auto cat = std::make_unique<ExprAST>();
  cat->kind = ExprAST::Kind::Concat;
  cat->loc = loc;
  for (size_t i = 0; i < span.count; ++i) {
    cat->children.push_back(makeMemberRefExpr11(
        view.varName, view.rootStruct->leaves[span.offset + i].flatName, loc));
  }
  return {std::move(cat), span.type};
}

LoweredExprResult11 applyRemainingStepsOnStructVar11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env,
    const StructVarSliceView11 &view, size_t stepIdx, const LeafSpan11 &span) {
  if (stepIdx >= view.steps->size())
    return buildStructVarLeavesConcat11(view, span, view.wholeLoc);

  const AccessStep11 &st = (*view.steps)[stepIdx];
  if (!st.isMember) {
    auto baseVal = buildStructVarLeavesConcat11(view, span, st.loc);
    return lowerBitSelectOrSliceOnValue11(low, env, std::move(baseVal), st);
  }
  if (span.type.kind != SigType11::Kind::Struct ||
      !low.structs().count(span.type.typeName)) {
    low.diag().error("E4021", "sema", st.loc,
                     "member access on non-struct value");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  const auto &si = low.structs().at(span.type.typeName);
  const auto *fi = findStructField11(si, st.memberName);
  if (!fi) {
    low.diag().error("E4021", "sema", st.loc,
                     "struct '" + si.name + "' has no member '" +
                         st.memberName + "'");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  if (fi->arrayCount == 0) {
    LeafSpan11 sub{span.offset + fi->leafOffset, fi->leafCount, fi->elemType};
    return applyRemainingStepsOnStructVar11(low, env, view, stepIdx + 1, sub);
  }
  if (stepIdx + 1 == view.steps->size()) {
    LeafSpan11 packed{span.offset + fi->leafOffset, fi->leafCount,
                      SigType11{SigType11::Kind::Bits, fi->width, ""}};
    return buildStructVarLeavesConcat11(view, packed, view.wholeLoc);
  }
  if (stepIdx + 1 >= view.steps->size() || (*view.steps)[stepIdx + 1].isMember ||
      (*view.steps)[stepIdx + 1].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", st.loc,
                     "struct member array '" + fi->name +
                         "' requires an element index");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
  }
  const AccessStep11 &idxStep = (*view.steps)[stepIdx + 1];
  size_t elemLeaves = fi->leafCount / fi->arrayCount;
  FeAPInt kv(256, 0);
  if (low.evalConstIntVal(idxStep.indexExpr, env.consts, kv, &env)) {
    if (kv.isNegative() || kv.uge(FeAPInt(256, fi->arrayCount))) {
      low.diag().error("E4012", "sema", idxStep.loc,
                       "struct member array index out of bounds");
      return {Edition11Lowerer::makeIdentExpr("<invalid>", idxStep.loc), {}};
    }
    auto k = static_cast<size_t>(kv.getZExtValue());
    LeafSpan11 sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    return applyRemainingStepsOnStructVar11(low, env, view, stepIdx + 2, sub);
  }
  auto lowIdx = low.lowerExpr(idxStep.indexExpr, env);
  std::vector<LoweredExprResult11> elemRes;
  elemRes.reserve(fi->arrayCount);
  for (unsigned k = 0; k < fi->arrayCount; ++k) {
    LeafSpan11 sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    elemRes.push_back(
        applyRemainingStepsOnStructVar11(low, env, view, stepIdx + 2, sub));
  }
  return buildDynamicReadMux11(low, env, std::move(lowIdx), fi->arrayCount,
                               elemRes, idxStep.loc);
}

LoweredExprResult11 applyStepsOnFlatValue11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env, LoweredExprResult11 cur,
    const std::vector<AccessStep11> &steps, size_t stepIdx) {
  while (stepIdx < steps.size()) {
    const AccessStep11 &st = steps[stepIdx];
    if (!st.isMember) {
      cur = lowerBitSelectOrSliceOnValue11(low, env, std::move(cur), st);
      ++stepIdx;
      continue;
    }
    if (cur.type.kind != SigType11::Kind::Struct ||
        !low.structs().count(cur.type.typeName)) {
      low.diag().error("E4021", "sema", st.loc,
                       "member access '." + st.memberName +
                           "' requires a struct value");
      return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
    }
    low.addReq("NSX-8.6-002");
    const auto &si = low.structs().at(cur.type.typeName);
    const auto *fi = findStructField11(si, st.memberName);
    if (!fi) {
      low.diag().error("E4021", "sema", st.loc,
                       "struct '" + si.name + "' has no member '" +
                           st.memberName + "'");
      return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
    }
    std::string bw = low.bindExprToHelperWire(
        env, std::move(cur.expr), si.totalWidth, st.loc, "nsx11_sv");
    if (fi->arrayCount == 0) {
      cur = {Edition11Lowerer::makeSliceOrBitExpr(
                 Edition11Lowerer::makeIdentExpr(bw, st.loc), fi->msb, fi->lsb,
                 st.loc),
             fi->elemType};
      ++stepIdx;
      continue;
    }
    if (stepIdx + 1 == steps.size()) {
      return {Edition11Lowerer::makeSliceOrBitExpr(
                  Edition11Lowerer::makeIdentExpr(bw, st.loc), fi->msb, fi->lsb,
                  st.loc),
              SigType11{SigType11::Kind::Bits, fi->width, ""}};
    }
    if ((*(&steps))[stepIdx + 1].isMember ||
        steps[stepIdx + 1].sliceLoExpr != nullptr) {
      low.diag().error("E4016", "sema", st.loc,
                       "struct member array '" + fi->name +
                           "' requires an element index");
      return {Edition11Lowerer::makeIdentExpr("<invalid>", st.loc), {}};
    }
    const AccessStep11 &idxSt = steps[stepIdx + 1];
    unsigned elemW = fi->elemType.width;
    FeAPInt kv(256, 0);
    if (low.evalConstIntVal(idxSt.indexExpr, env.consts, kv, &env)) {
      if (kv.isNegative() || kv.uge(FeAPInt(256, fi->arrayCount))) {
        low.diag().error("E4012", "sema", idxSt.loc,
                         "struct member array index out of bounds");
        return {Edition11Lowerer::makeIdentExpr("<invalid>", idxSt.loc), {}};
      }
      auto k = static_cast<unsigned>(kv.getZExtValue());
      unsigned hi = fi->msb - (k * elemW);
      unsigned lo = hi - elemW + 1U;
      cur = {Edition11Lowerer::makeSliceOrBitExpr(
                 Edition11Lowerer::makeIdentExpr(bw, st.loc), hi, lo,
                 idxSt.loc),
             fi->elemType};
      stepIdx += 2;
      continue;
    }
    auto lowIdx = low.lowerExpr(idxSt.indexExpr, env);
    std::vector<LoweredExprResult11> elems;
    elems.reserve(fi->arrayCount);
    for (unsigned k = 0; k < fi->arrayCount; ++k) {
      unsigned hi = fi->msb - (k * elemW);
      unsigned lo = hi - elemW + 1U;
      elems.push_back(applyStepsOnFlatValue11(
          low, env,
          {Edition11Lowerer::makeSliceOrBitExpr(
               Edition11Lowerer::makeIdentExpr(bw, st.loc), hi, lo, idxSt.loc),
           fi->elemType},
          steps, stepIdx + 2));
    }
    return buildDynamicReadMux11(low, env, std::move(lowIdx), fi->arrayCount,
                                 elems, idxSt.loc);
  }
  return cur;
}

struct StructVarWriteCtx11 {
  Edition11Lowerer *low = nullptr;
  ModuleLoweringEnv11 *env = nullptr;
  std::string varName;
  const StructInfo11 *rootStruct = nullptr;
  const std::vector<AccessStep11> *steps = nullptr;
  const StmtAST *origSt = nullptr;
  std::string cachedRhsWire;
  bool rhsEvaluated = false;

  bool ensureRhsReady(const SigType11 &expectedType) {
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
            Edition11Lowerer::makeBitsLitExpr(targetW, cv, origSt->opLoc);
      } else {
        rhsRes.expr =
            wrapWidthCast11(std::move(rhsRes.expr), targetW, origSt->opLoc);
      }
    }
    cachedRhsWire = low->bindExprToHelperWire(
        *env, std::move(rhsRes.expr), targetW, origSt->opLoc, "nsx11_aw");
    return true;
  }
};

bool emitStructVarLeafWrites11(StructVarWriteCtx11 &ctx, const LeafSpan11 &span,
                               std::vector<std::unique_ptr<StmtAST>> &out) {
  if (!ctx.ensureRhsReady(span.type))
    return false;
  const StmtAST *st = ctx.origSt;
  if (span.count == 1) {
    const auto &lf = ctx.rootStruct->leaves[span.offset];
    out.push_back(makeSimpleAssignStmt11(
        makeMemberRefExpr11(ctx.varName, lf.flatName, st->lhsLoc), ctx.varName,
        Edition11Lowerer::makeIdentExpr(ctx.cachedRhsWire, st->opLoc),
        st->isSync, st->loc));
    return true;
  }
  unsigned curHi = std::max(1U, span.type.width);
  for (size_t i = 0; i < span.count; ++i) {
    const auto &lf = ctx.rootStruct->leaves[span.offset + i];
    unsigned msb = curHi - 1U;
    unsigned lsb = curHi - lf.width;
    curHi -= lf.width;
    out.push_back(makeSimpleAssignStmt11(
        makeMemberRefExpr11(ctx.varName, lf.flatName, st->lhsLoc), ctx.varName,
        Edition11Lowerer::makeSliceOrBitExpr(
            Edition11Lowerer::makeIdentExpr(ctx.cachedRhsWire, st->opLoc), msb,
            lsb, st->opLoc),
        st->isSync, st->loc));
  }
  return true;
}

bool emitStructVarLeafBitSliceWrite11(
    StructVarWriteCtx11 &ctx, const LeafSpan11 &span, const AccessStep11 &st,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (span.count != 1) {
    ctx.low->diag().error(
        "E4031", "sema", st.loc,
        "cannot assign to bit-slice of composite struct value");
    return false;
  }
  SigType11 sliceTargetType{};
  if (!ctx.ensureRhsReady(sliceTargetType))
    return false;
  const auto &lf = ctx.rootStruct->leaves[span.offset];
  auto baseMem = makeMemberRefExpr11(ctx.varName, lf.flatName, st.loc);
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
  out.push_back(makeSimpleAssignStmt11(
      std::move(lhsNode), ctx.varName,
      Edition11Lowerer::makeIdentExpr(ctx.cachedRhsWire, ctx.origSt->opLoc),
      ctx.origSt->isSync, ctx.origSt->loc));
  return true;
}

bool emitStructVarChainWrite11(StructVarWriteCtx11 &ctx, size_t stepIdx,
                               const LeafSpan11 &span,
                               std::vector<std::unique_ptr<StmtAST>> &out) {
  if (stepIdx >= ctx.steps->size())
    return emitStructVarLeafWrites11(ctx, span, out);

  const AccessStep11 &st = (*ctx.steps)[stepIdx];
  if (!st.isMember)
    return emitStructVarLeafBitSliceWrite11(ctx, span, st, out);

  if (span.type.kind != SigType11::Kind::Struct ||
      !ctx.low->structs().count(span.type.typeName)) {
    ctx.low->diag().error("E4021", "sema", st.loc,
                          "member assignment on non-struct target");
    return false;
  }
  const auto &si = ctx.low->structs().at(span.type.typeName);
  const auto *fi = findStructField11(si, st.memberName);
  if (!fi) {
    ctx.low->diag().error("E4021", "sema", st.loc,
                          "struct '" + si.name + "' has no member '" +
                              st.memberName + "'");
    return false;
  }
  if (fi->arrayCount == 0) {
    LeafSpan11 sub{span.offset + fi->leafOffset, fi->leafCount, fi->elemType};
    return emitStructVarChainWrite11(ctx, stepIdx + 1, sub, out);
  }

  if (stepIdx + 1 >= ctx.steps->size() || (*ctx.steps)[stepIdx + 1].isMember ||
      (*ctx.steps)[stepIdx + 1].sliceLoExpr != nullptr) {
    ctx.low->diag().error("E4016", "sema", st.loc,
                          "struct member array '" + fi->name +
                              "' requires an element index");
    return false;
  }
  const AccessStep11 &idxSt = (*ctx.steps)[stepIdx + 1];
  size_t elemLeaves = fi->leafCount / fi->arrayCount;
  FeAPInt kv(256, 0);
  if (ctx.low->evalConstIntVal(idxSt.indexExpr, ctx.env->consts, kv, ctx.env)) {
    if (kv.isNegative() || kv.uge(FeAPInt(256, fi->arrayCount))) {
      ctx.low->diag().error("E4012", "sema", idxSt.loc,
                            "struct member array index out of bounds");
      return false;
    }
    auto k = static_cast<size_t>(kv.getZExtValue());
    LeafSpan11 sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    return emitStructVarChainWrite11(ctx, stepIdx + 2, sub, out);
  }

  ctx.low->addReq("NSX-8.7-005");
  DynamicIdxWire11 dynIdx;
  if (!prepareDynamicIndexWire11(*ctx.low, *ctx.env, idxSt.indexExpr, idxSt.loc,
                                 "NSX-8.7-005", dynIdx)) {
    return false;
  }
  auto anySt = std::make_unique<StmtAST>();
  anySt->kind = StmtAST::Kind::Any;
  anySt->loc = ctx.origSt->loc;
  for (unsigned k = 0; k < fi->arrayCount; ++k) {
    if (!indexFitsInWidth11(k, dynIdx.width))
      continue;
    std::vector<std::unique_ptr<StmtAST>> brStmts;
    LeafSpan11 sub{span.offset + fi->leafOffset + (k * elemLeaves), elemLeaves,
                   fi->elemType};
    if (!emitStructVarChainWrite11(ctx, stepIdx + 2, sub, brStmts))
      return false;
    appendGuardedWriteBranch11(*anySt, dynIdx, k, ctx.origSt->loc, brStmts);
  }
  if (!anySt->branches.empty())
    out.push_back(std::move(anySt));
  return true;
}

LoweredExprResult11 lowerCtrlArrayRead11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env, const std::string &name,
    const CtrlArrayInfo11 &cai, const std::vector<AccessStep11> &steps,
    const SourceLoc &loc) {
  low.addReq("NSX-8.7-003");
  if (steps[0].isMember || steps[0].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", loc,
                     "control port array '" + name +
                         "' requires an element index",
                     "NSX-8.7-003");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  FeAPInt kv(256, 0);
  if (!low.evalConstIntVal(steps[0].indexExpr, env.consts, kv, &env)) {
    low.diag().error("E4010", "sema", steps[0].loc,
                     "control port array index must be a compile-time integer",
                     "NSX-8.7-003");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  if (kv.isNegative() || kv.uge(FeAPInt(256, cai.count))) {
    low.diag().error("E4012", "sema", steps[0].loc,
                     "control port array index out of bounds", "NSX-8.7-003");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  std::string fnElem = cai.elemNames[static_cast<size_t>(kv.getZExtValue())];
  return applyStepsOnFlatValue11(
      low, env,
      {Edition11Lowerer::makeIdentExpr(fnElem, steps[0].loc),
       SigType11{SigType11::Kind::Bits, 1U, ""}},
      steps, 1);
}

LoweredExprResult11 lowerArrayReadChain11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env, const std::string &name,
    const ArrayInfo11 &arr, const std::vector<AccessStep11> &steps,
    const SourceLoc &loc) {
  if (steps[0].isMember || steps[0].sliceLoExpr != nullptr) {
    low.diag().error("E4016", "sema", loc,
                     "array '" + name + "' requires an element index");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  FeAPInt kv(256, 0);
  bool isConst = low.evalConstIntVal(steps[0].indexExpr, env.consts, kv, &env);
  if (arr.kind == ArrayInfo11::Kind::IoPort && !isConst) {
    low.addReq("NSX-8.7-003");
    low.diag().error("E4010", "sema", steps[0].loc,
                     "I/O port array '" + name +
                         "' index must be a compile-time integer",
                     "NSX-8.7-003");
    return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
  }
  auto lowerElem = [&](unsigned k) -> LoweredExprResult11 {
    const std::string &elemName = arr.elemNames[k];
    bool isStructVar = (arr.kind == ArrayInfo11::Kind::StructVarWire ||
                        arr.kind == ArrayInfo11::Kind::StructVarReg);
    if (isStructVar && low.structs().count(arr.elemType.typeName) > 0) {
      if (steps.size() == 1) {
        return {Edition11Lowerer::makeIdentExpr(elemName, steps[0].loc),
                arr.elemType};
      }
      const auto &si = low.structs().at(arr.elemType.typeName);
      StructVarSliceView11 view{elemName, &si, &steps, loc};
      LeafSpan11 span{0, si.leaves.size(), arr.elemType};
      return applyRemainingStepsOnStructVar11(low, env, view, 1, span);
    }
    return applyStepsOnFlatValue11(
        low, env,
        {Edition11Lowerer::makeIdentExpr(elemName, steps[0].loc), arr.elemType},
        steps, 1);
  };
  if (isConst) {
    if (arr.kind == ArrayInfo11::Kind::IoPort)
      low.addReq("NSX-8.7-003");
    if (kv.isNegative() || kv.uge(FeAPInt(256, arr.count))) {
      low.diag().error("E4012", "sema", steps[0].loc,
                       "array index out of bounds for '" + name + "'",
                       arr.kind == ArrayInfo11::Kind::IoPort ? "NSX-8.7-003"
                                                             : "NSX-8.7-001");
      return {Edition11Lowerer::makeIdentExpr("<invalid>", loc), {}};
    }
    return lowerElem(static_cast<unsigned>(kv.getZExtValue()));
  }
  auto lowIdx = low.lowerExpr(steps[0].indexExpr, env);
  std::vector<LoweredExprResult11> elemExprs;
  elemExprs.reserve(arr.count);
  for (unsigned k = 0; k < arr.count; ++k)
    elemExprs.push_back(lowerElem(k));
  return buildDynamicReadMux11(low, env, std::move(lowIdx), arr.count,
                               elemExprs, steps[0].loc);
}

std::unique_ptr<ExprAST> resolveChildInstanceRef11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env, const ExprAST *root,
    const std::vector<AccessStep11> &steps, size_t &memberStepOut) {
  memberStepOut = 0;
  auto childRef = Edition11Lowerer::makeIdentExpr(root->name, root->loc);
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

bool resolveChildPortArrayElem11(Edition11Lowerer &low,
                                 ModuleLoweringEnv11 &env,
                                 const ArrayInfo11 &pai,
                                 const std::vector<AccessStep11> &steps,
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

bool tryLowerChildInstanceAccess11(Edition11Lowerer &low,
                                   ModuleLoweringEnv11 &env,
                                   const ExprAST *root,
                                   const DeclareInfo11 &dInfo,
                                   const std::vector<AccessStep11> &steps,
                                   LoweredExprResult11 &out) {
  size_t memberStep = 0;
  auto childRef = resolveChildInstanceRef11(low, env, root, steps, memberStep);
  if (memberStep >= steps.size() || !steps[memberStep].isMember)
    return false;
  const std::string &pName = steps[memberStep].memberName;
  auto pait = dInfo.portArrays.find(pName);
  if (pait != dInfo.portArrays.end()) {
    std::string elemName;
    if (!resolveChildPortArrayElem11(low, env, pait->second, steps, memberStep,
                                     elemName)) {
      out = {Edition11Lowerer::makeIdentExpr("<invalid>", root->loc), {}};
      return true;
    }
    auto ma = std::make_unique<ExprAST>();
    ma->kind = ExprAST::Kind::MemberAccess;
    ma->loc = steps[memberStep].loc;
    ma->name = std::move(elemName);
    ma->children.push_back(std::move(childRef));
    out = applyStepsOnFlatValue11(
        low, env, {std::move(ma), pait->second.elemType}, steps,
        memberStep + 2);
    return true;
  }
  auto pit = dInfo.ports.find(pName);
  if (pit != dInfo.ports.end() && pit->second.kind == SigType11::Kind::Struct &&
      memberStep + 1 < steps.size()) {
    auto ma = std::make_unique<ExprAST>();
    ma->kind = ExprAST::Kind::MemberAccess;
    ma->loc = steps[memberStep].loc;
    ma->name = pName;
    ma->children.push_back(std::move(childRef));
    out = applyStepsOnFlatValue11(low, env, {std::move(ma), pit->second}, steps,
                                  memberStep + 1);
    return true;
  }
  return false;
}

struct AssignChainQuery11 {
  Edition11Lowerer *low = nullptr;
  ModuleLoweringEnv11 *env = nullptr;
  const StmtAST *st = nullptr;
  const ExprAST *root = nullptr;
  const std::vector<AccessStep11> *steps = nullptr;
};

struct ArrayElemWriteState11 {
  const AssignChainQuery11 *q = nullptr;
  const ArrayInfo11 *arr = nullptr;
  std::string cachedRhsWire;
  bool rhsEvaluated = false;
};

bool emitSingleArrayElemWrite11(ArrayElemWriteState11 &ws, unsigned k,
                                std::vector<std::unique_ptr<StmtAST>> &dest) {
  Edition11Lowerer &low = *ws.q->low;
  ModuleLoweringEnv11 &env = *ws.q->env;
  const StmtAST *st = ws.q->st;
  const auto &steps = *ws.q->steps;
  const ArrayInfo11 &arr = *ws.arr;
  const std::string &elemName = arr.elemNames[k];
  bool isStructVar = (arr.kind == ArrayInfo11::Kind::StructVarWire ||
                      arr.kind == ArrayInfo11::Kind::StructVarReg);
  if (isStructVar && low.structs().count(arr.elemType.typeName) > 0 &&
      steps.size() > 1) {
    const auto &si = low.structs().at(arr.elemType.typeName);
    StructVarWriteCtx11 ctx{&low,   &env, elemName,         &si,
                            &steps, st,   ws.cachedRhsWire, ws.rhsEvaluated};
    LeafSpan11 span{0, si.leaves.size(), arr.elemType};
    bool ok = emitStructVarChainWrite11(ctx, 1, span, dest);
    ws.cachedRhsWire = ctx.cachedRhsWire;
    ws.rhsEvaluated = ctx.rhsEvaluated;
    return ok;
  }
  if (!ws.rhsEvaluated) {
    ws.rhsEvaluated = true;
    auto rhsRes = low.lowerExpr(st->rhs.get(), env);
    SigType11 expT = (steps.size() == 1) ? arr.elemType : SigType11{};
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
        rhsRes.expr = Edition11Lowerer::makeBitsLitExpr(rw, cv, st->opLoc);
      else
        rhsRes.expr = wrapWidthCast11(std::move(rhsRes.expr), rw, st->opLoc);
    }
    ws.cachedRhsWire = low.bindExprToHelperWire(env, std::move(rhsRes.expr), rw,
                                                st->opLoc, "nsx11_aw");
  }
  std::unique_ptr<ExprAST> lhsE =
      Edition11Lowerer::makeIdentExpr(elemName, steps[0].loc);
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
  dest.push_back(makeSimpleAssignStmt11(
      std::move(lhsE), elemName,
      Edition11Lowerer::makeIdentExpr(ws.cachedRhsWire, st->opLoc), st->isSync,
      st->loc));
  return true;
}

bool lowerArrayAssignStmt11(const AssignChainQuery11 &q,
                            const ArrayInfo11 &arr,
                            std::vector<std::unique_ptr<StmtAST>> &out) {
  Edition11Lowerer &low = *q.low;
  ModuleLoweringEnv11 &env = *q.env;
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
  if (arr.kind == ArrayInfo11::Kind::IoPort && !isConst) {
    low.addReq("NSX-8.7-003");
    low.diag().error("E4010", "sema", steps[0].loc,
                     "I/O port array '" + arrName +
                         "' index must be a compile-time integer",
                     "NSX-8.7-003");
    std::swap(preBefore, env.pendingPreStmts);
    return true;
  }

  ArrayElemWriteState11 ws{&q, &arr, "", false};
  std::vector<std::unique_ptr<StmtAST>> coreStmts;
  if (isConst) {
    if (arr.kind == ArrayInfo11::Kind::IoPort)
      low.addReq("NSX-8.7-003");
    if (kv.isNegative() || kv.uge(FeAPInt(256, arr.count))) {
      low.diag().error("E4012", "sema", steps[0].loc,
                       "array index out of bounds for '" + arrName + "'",
                       arr.kind == ArrayInfo11::Kind::IoPort ? "NSX-8.7-003"
                                                             : "NSX-8.7-001");
      std::swap(preBefore, env.pendingPreStmts);
      return true;
    }
    if (!emitSingleArrayElemWrite11(
            ws, static_cast<unsigned>(kv.getZExtValue()), coreStmts)) {
      std::swap(preBefore, env.pendingPreStmts);
      return true;
    }
    wrapPreAndCoreIntoOut11(st->loc, env, preBefore, coreStmts, out);
    return true;
  }

  low.addReq("NSX-8.7-005");
  DynamicIdxWire11 dynIdx;
  if (!prepareDynamicIndexWire11(low, env, steps[0].indexExpr, steps[0].loc,
                                 "NSX-8.7-005", dynIdx)) {
    std::swap(preBefore, env.pendingPreStmts);
    return true;
  }
  auto anySt = std::make_unique<StmtAST>();
  anySt->kind = StmtAST::Kind::Any;
  anySt->loc = st->loc;
  for (unsigned k = 0; k < arr.count; ++k) {
    if (!indexFitsInWidth11(k, dynIdx.width))
      continue;
    std::vector<std::unique_ptr<StmtAST>> brStmts;
    if (!emitSingleArrayElemWrite11(ws, k, brStmts)) {
      std::swap(preBefore, env.pendingPreStmts);
      return true;
    }
    appendGuardedWriteBranch11(*anySt, dynIdx, k, st->loc, brStmts);
  }
  if (!anySt->branches.empty())
    coreStmts.push_back(std::move(anySt));
  wrapPreAndCoreIntoOut11(st->loc, env, preBefore, coreStmts, out);
  return true;
}

bool tryLowerChildPortArrayWrite11(const AssignChainQuery11 &q,
                                   const DeclareInfo11 &dInfo,
                                   std::vector<std::unique_ptr<StmtAST>> &out) {
  Edition11Lowerer &low = *q.low;
  ModuleLoweringEnv11 &env = *q.env;
  const StmtAST *st = q.st;
  const ExprAST *root = q.root;
  const auto &steps = *q.steps;
  size_t memberStep = 0;
  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);
  auto childRef = resolveChildInstanceRef11(low, env, root, steps, memberStep);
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
  if (!resolveChildPortArrayElem11(low, env, pait->second, steps, memberStep,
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
  core.push_back(makeSimpleAssignStmt11(
      std::move(ma), root->name, std::move(rhsRes.expr), st->isSync, st->loc));
  wrapPreAndCoreIntoOut11(st->loc, env, preBefore, core, out);
  return true;
}

const StructInfo11 *lookupStructRoot11(const Edition11Lowerer &low,
                                       const ModuleLoweringEnv11 &env,
                                       const std::string &name,
                                       SigType11 &sigTypeOut,
                                       bool &isIoPortOut) {
  auto sigIt = env.sigs.find(name);
  if (sigIt == env.sigs.end() || sigIt->second.kind != SigType11::Kind::Struct)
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

bool tryLowerBindingOrConstStructAccess11(
    Edition11Lowerer &low, ModuleLoweringEnv11 &env, const ExprAST *root,
    const std::vector<AccessStep11> &steps, LoweredExprResult11 &out,
    bool &handledOut) {
  handledOut = false;
  if (auto lbIt = env.inlineLocalBindings.find(root->name);
      lbIt != env.inlineLocalBindings.end()) {
    handledOut = true;
    if (lbIt->second.type.kind != SigType11::Kind::Struct)
      return false;
    out = applyStepsOnFlatValue11(
        low, env,
        {Edition11Lowerer::cloneExprBasic(lbIt->second.expr.get()),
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
  out = applyStepsOnFlatValue11(
      low, env,
      {Edition11Lowerer::makeBitsLitExpr(cv.width, cv.intVal, root->loc),
       SigType11{SigType11::Kind::Struct, cv.width, cv.structType}},
      steps, 0);
  return true;
}

} // namespace

// @req NSX-8.6-002
// @req NSX-8.6-003
// @req NSX-8.7-003
// @req NSX-8.7-004
bool Edition11Lowerer::tryLowerComplexAccessExpr11(const ExprAST *e,
                                                   ModuleLoweringEnv11 &env,
                                                   LoweredExprResult11 &out) {
  const ExprAST *root = nullptr;
  std::vector<AccessStep11> steps;
  if (!collectPostfixChain11(e, root, steps) || !root)
    return false;

  if (root->kind != ExprAST::Kind::Ident) {
    if (!steps[0].isMember)
      return false;
    auto baseRes = lowerExpr(root, env);
    if (baseRes.type.kind != SigType11::Kind::Struct)
      return false;
    out = applyStepsOnFlatValue11(*this, env, std::move(baseRes), steps, 0);
    return true;
  }

  bool bindingHandled = false;
  bool bindingOk = tryLowerBindingOrConstStructAccess11(
      *this, env, root, steps, out, bindingHandled);
  if (bindingHandled)
    return bindingOk;
  if (auto cait = env.ctrlArrays.find(root->name); cait != env.ctrlArrays.end()) {
    out = lowerCtrlArrayRead11(*this, env, root->name, cait->second, steps,
                               e->loc);
    return true;
  }
  if (auto ait = env.arrays.find(root->name); ait != env.arrays.end()) {
    out = lowerArrayReadChain11(*this, env, root->name, ait->second, steps,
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
    out = applyStepsOnFlatValue11(
        *this, env, {std::move(mr), mit->second.wordType}, steps, 1);
    return true;
  }
  if (auto cit = env.childModules.find(root->name);
      cit != env.childModules.end()) {
    auto dit = declares_.find(cit->second);
    if (dit != declares_.end() &&
        tryLowerChildInstanceAccess11(*this, env, root, dit->second, steps,
                                      out)) {
      return true;
    }
  }
  SigType11 sigT;
  bool isIoPort = false;
  const StructInfo11 *si =
      lookupStructRoot11(*this, env, root->name, sigT, isIoPort);
  if (!si)
    return false;
  if (isIoPort) {
    out = applyStepsOnFlatValue11(
        *this, env, {makeIdentExpr(root->name, root->loc), sigT}, steps, 0);
    return true;
  }
  StructVarSliceView11 view{root->name, si, &steps, e->loc};
  LeafSpan11 span{0, si->leaves.size(), sigT};
  out = applyRemainingStepsOnStructVar11(*this, env, view, 0, span);
  return true;
}

// @req NSX-8.6-002
// @req NSX-8.6-003
// @req NSX-8.7-003
// @req NSX-8.7-005
bool Edition11Lowerer::tryLowerComplexAssignStmt11(
    const StmtAST *st, ModuleLoweringEnv11 &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (st->isLhsUnpack || !st->lhsExpr)
    return false;
  const ExprAST *root = nullptr;
  std::vector<AccessStep11> steps;
  if (!collectPostfixChain11(st->lhsExpr.get(), root, steps) || !root ||
      root->kind != ExprAST::Kind::Ident) {
    return false;
  }

  AssignChainQuery11 q{this, &env, st, root, &steps};
  if (auto ait = env.arrays.find(root->name); ait != env.arrays.end())
    return lowerArrayAssignStmt11(q, ait->second, out);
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
    auto asn = makeSimpleAssignStmt11(std::move(lhsSel), root->name,
                                      std::move(rhsRes.expr), st->isSync,
                                      st->loc);
    asn->lhsHasSingleIndex = true;
    std::vector<std::unique_ptr<StmtAST>> core;
    core.push_back(std::move(asn));
    wrapPreAndCoreIntoOut11(st->loc, env, preBefore, core, out);
    return true;
  }
  if (auto cit = env.childModules.find(root->name);
      cit != env.childModules.end()) {
    auto dit = declares_.find(cit->second);
    if (dit != declares_.end() &&
        tryLowerChildPortArrayWrite11(q, dit->second, out)) {
      return true;
    }
  }
  SigType11 sigT;
  bool isIoPort = false;
  const StructInfo11 *si =
      lookupStructRoot11(*this, env, root->name, sigT, isIoPort);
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
  StructVarWriteCtx11 ctx{this, &env, root->name, si, &steps, st, "", false};
  LeafSpan11 span{0, si->leaves.size(), sigT};
  std::vector<std::unique_ptr<StmtAST>> coreStmts;
  if (emitStructVarChainWrite11(ctx, 0, span, coreStmts))
    wrapPreAndCoreIntoOut11(st->loc, env, preBefore, coreStmts, out);
  else
    std::swap(preBefore, env.pendingPreStmts);
  return true;
}

} // namespace nsx::fe::ed11_detail
