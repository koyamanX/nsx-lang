// SPDX-License-Identifier: Apache-2.0
#include "Edition11Internal.h"

#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::fe::ed11_detail {

namespace {

FeAPInt lowOnesMask(unsigned width, unsigned onesCount) {
  if (onesCount == 0)
    return FeAPInt(width, 0);
  if (onesCount >= width)
    return FeAPInt::getAllOnes(width);
  return FeAPInt::getAllOnes(width).lshr(width - onesCount);
}

void decomposeIntervalRec(unsigned width, unsigned bit,
                          const FeAPInt &blockBase, const FeAPInt &lo,
                          const FeAPInt &hi,
                          std::vector<TernaryCube11> &out) {
  FeAPInt mask = lowOnesMask(width, bit);
  FeAPInt blockMax = blockBase | mask;
  if (hi.ult(blockBase) || blockMax.ult(lo))
    return;
  if (lo.ule(blockBase) && blockMax.ule(hi)) {
    out.push_back(TernaryCube11{width, blockBase, mask});
    return;
  }
  if (bit == 0)
    return;
  unsigned nextBit = bit - 1;
  decomposeIntervalRec(width, nextBit, blockBase, lo, hi, out);
  FeAPInt upperBase = blockBase;
  upperBase.setBit(nextBit);
  decomposeIntervalRec(width, nextBit, upperBase, lo, hi, out);
}

std::vector<TernaryCube11> decomposeIntervalToCubes(unsigned width,
                                                    const FeAPInt &lo,
                                                    const FeAPInt &hi) {
  std::vector<TernaryCube11> out;
  decomposeIntervalRec(width, width, FeAPInt(width, 0), lo, hi, out);
  return out;
}

TernaryCube11 concatTwoCubes(const TernaryCube11 &hiCube,
                             const TernaryCube11 &loCube) {
  unsigned totalW = hiCube.width + loCube.width;
  FeAPInt v = (hiCube.val.zext(totalW) << loCube.width) |
              loCube.val.zext(totalW);
  FeAPInt m = (hiCube.mask.zext(totalW) << loCube.width) |
              loCube.mask.zext(totalW);
  return TernaryCube11{totalW, std::move(v), std::move(m)};
}

std::vector<TernaryCube11>
cartesianConcatCubes(const std::vector<TernaryCube11> &lhs,
                     const std::vector<TernaryCube11> &rhs) {
  if (lhs.empty())
    return {};
  std::vector<TernaryCube11> out;
  out.reserve(lhs.size() * rhs.size());
  for (const auto &a : lhs) {
    for (const auto &b : rhs)
      out.push_back(concatTwoCubes(a, b));
  }
  return out;
}

bool cubesOverlap(const TernaryCube11 &a, const TernaryCube11 &b) {
  FeAPInt fixedBoth = (~a.mask) & (~b.mask);
  return (fixedBoth & (a.val ^ b.val)).isZero();
}

bool isCubeCoveredBy(const TernaryCube11 &cube,
                     const std::vector<TernaryCube11> &cover,
                     FeAPInt *witnessOut) {
  std::vector<TernaryCube11> active;
  active.reserve(cover.size());
  for (const auto &p : cover) {
    if (cubesOverlap(cube, p)) {
      if ((cube.mask & (~p.mask)).isZero())
        return true;
      active.push_back(p);
    }
  }
  if (active.empty()) {
    if (witnessOut)
      *witnessOut = cube.val;
    return false;
  }
  int splitBit = -1;
  for (int b = static_cast<int>(cube.width) - 1; b >= 0; --b) {
    auto ub = static_cast<unsigned>(b);
    if (!cube.mask[ub])
      continue;
    for (const auto &p : active) {
      if (!p.mask[ub]) {
        splitBit = b;
        break;
      }
    }
    if (splitBit >= 0)
      break;
  }
  if (splitBit < 0)
    return true;
  auto sb = static_cast<unsigned>(splitBit);
  TernaryCube11 c0 = cube;
  c0.mask.clearBit(sb);
  c0.val.clearBit(sb);
  if (!isCubeCoveredBy(c0, active, witnessOut))
    return false;
  TernaryCube11 c1 = cube;
  c1.mask.clearBit(sb);
  c1.val.setBit(sb);
  return isCubeCoveredBy(c1, active, witnessOut);
}

bool patternContainsTopWildcard(const PatternAST *pat) {
  if (!pat)
    return false;
  if (pat->kind == PatternAST::Kind::Wildcard)
    return true;
  if (pat->kind == PatternAST::Kind::Or) {
    return std::any_of(pat->items.begin(), pat->items.end(),
                       [](const std::unique_ptr<PatternAST> &item) {
                         return patternContainsTopWildcard(item.get());
                       });
  }
  if (pat->kind == PatternAST::Kind::Tuple) {
    return !pat->items.empty() &&
           std::all_of(pat->items.begin(), pat->items.end(),
                       [](const std::unique_ptr<PatternAST> &item) {
                         return patternContainsTopWildcard(item.get());
                       });
  }
  return false;
}

std::unique_ptr<ExprAST> makeBinExpr(BinaryOpKind op,
                                     std::unique_ptr<ExprAST> l,
                                     std::unique_ptr<ExprAST> r,
                                     const SourceLoc &loc) {
  auto b = std::make_unique<ExprAST>();
  b->kind = ExprAST::Kind::Binary;
  b->binaryOp = op;
  b->loc = loc;
  b->children.push_back(std::move(l));
  b->children.push_back(std::move(r));
  return b;
}

bool exprMayHaveSideEffect(const ExprAST *e) {
  if (!e)
    return false;
  if (e->kind == ExprAST::Kind::IncDec)
    return true;
  if (e->kind == ExprAST::Kind::Call) {
    if (e->callee && e->callee->kind == ExprAST::Kind::Ident) {
      const std::string &nm = e->callee->name;
      if (nm == "_int" || nm == "_real" || nm == "_sqrt" || nm == "_pow" ||
          nm == "_log10") {
        return std::any_of(e->callArgs.begin(), e->callArgs.end(),
                           [](const CallArgAST &ca) {
                             return exprMayHaveSideEffect(ca.expr.get());
                           });
      }
    }
    return true;
  }
  return std::any_of(e->children.begin(), e->children.end(),
                     [](const std::unique_ptr<ExprAST> &ch) {
                       return exprMayHaveSideEffect(ch.get());
                     });
}

struct MatchTargetInfo11 {
  std::string wireName;
  std::unique_ptr<ExprAST> directExpr;
  SigType11 type;
  unsigned width = 1;
  SourceLoc loc;

  std::unique_ptr<ExprAST> makeRef() const {
    if (!wireName.empty())
      return Edition11Lowerer::makeIdentExpr(wireName, loc);
    return Edition11Lowerer::cloneExprBasic(directExpr.get());
  }
};

struct CompiledPatternArm11 {
  std::vector<TernaryCube11> cubes;
  std::unique_ptr<ExprAST> condExpr;
  SourceLoc loc;
  bool isCatchAll = false;
  bool isBareWildcard = false;
};

// @req NSX-8.1-006
bool validateMatchAttributes(Edition11Lowerer &low,
                             const std::vector<AttributeAST> &attrs,
                             bool &isExhaustiveOut) {
  isExhaustiveOut = false;
  bool ok = true;
  for (const auto &attr : attrs) {
    low.addReq("NSX-8.1-006");
    if (attr.name != "exhaustive") {
      low.diag().error("E4030", "sema", attr.loc,
                       "unsupported attribute '#[" + attr.name +
                           "]' on 'match' (only '#[exhaustive]' is supported)",
                       "NSX-8.1-006");
      ok = false;
      continue;
    }
    if (attr.hasParens || !attr.args.empty()) {
      low.diag().error("E4030", "sema", attr.loc,
                       "'#[exhaustive]' does not accept arguments",
                       "NSX-8.1-006");
      ok = false;
      continue;
    }
    isExhaustiveOut = true;
  }
  return ok;
}

bool resolveScalarBoundValue(Edition11Lowerer &low, const PatternAST *bound,
                             const MatchTargetInfo11 &target,
                             const ModuleLoweringEnv11 &env,
                             FeAPInt &valOut) {
  if (!bound)
    return false;
  if (bound->kind == PatternAST::Kind::EnumVariant) {
    if (target.type.kind != SigType11::Kind::Enum ||
        target.type.typeName != bound->typeName) {
      low.addReq("NSX-8.3-006");
      low.addReq("NSX-8.4-002");
      low.diag().error("E4031", "sema", bound->loc,
                       "enum pattern '" + bound->typeName +
                           "::" + bound->variantName +
                           "' does not match target type",
                       "NSX-8.4-002");
      return false;
    }
    auto eit = low.enums().find(bound->typeName);
    if (eit == low.enums().end())
      return false;
    auto vit = eit->second.variantMap.find(bound->variantName);
    if (vit == eit->second.variantMap.end()) {
      low.addReq("NSX-8.3-001");
      low.diag().error("E4021", "sema", bound->loc,
                       "unknown variant '" + bound->variantName +
                           "' in enum '" + bound->typeName + "'",
                       "NSX-8.3-001");
      return false;
    }
    valOut = vit->second.zextOrTrunc(target.width);
    return true;
  }
  if (bound->kind != PatternAST::Kind::Literal || !bound->litExpr)
    return false;
  if (target.type.kind == SigType11::Kind::Enum) {
    low.addReq("NSX-8.3-006");
    low.addReq("NSX-8.4-002");
    low.diag().error("E4031", "sema", bound->loc,
                     "cannot match enum '" + target.type.typeName +
                         "' against numeric literal",
                     "NSX-8.3-006");
    return false;
  }
  const ExprAST *le = bound->litExpr.get();
  if (le->kind == ExprAST::Kind::BitsLit && le->bitWidth != target.width) {
    low.addReq("NSX-8.4-002");
    low.diag().error("E4011", "sema", le->loc,
                     "pattern bit-string width (" +
                         std::to_string(le->bitWidth) +
                         ") does not match target width (" +
                         std::to_string(target.width) + ")",
                     "NSX-8.4-002");
    return false;
  }
  auto iv = low.evalConstInt(le, env.consts);
  if (!iv || iv->isNegative() || iv->getActiveBits() > target.width) {
    low.addReq("NSX-8.4-002");
    low.diag().error("E4031", "sema", bound->loc,
                     "pattern literal value out of range for " +
                         std::to_string(target.width) + "-bit target",
                     "NSX-8.4-002");
    return false;
  }
  valOut = iv->zextOrTrunc(target.width);
  return true;
}

bool decodeNamedWildcardPattern(Edition11Lowerer &low, const ExprAST *le,
                                unsigned targetW,
                                const ModuleLoweringEnv11 &env,
                                FeAPInt &valOut, FeAPInt &qMaskOut) {
  auto wit = env.consts.find(le->name);
  if (wit == env.consts.end() || wit->second.intVal.isNegative() ||
      wit->second.intVal.isZero() ||
      wit->second.intVal.getZExtValue() != targetW) {
    low.addReq("NSX-8.4-002");
    low.diag().error("E4011", "sema", le->loc,
                     "named pattern literal width does not match target width",
                     "NSX-8.4-002");
    return false;
  }
  unsigned bpd = bitsPerRadixDigit11(le->namedRadix);
  unsigned workW =
      std::max(targetW, static_cast<unsigned>(le->uintText.size()) * bpd);
  FeAPInt vb(workW, 0);
  FeAPInt qb(workW, 0);
  for (char ch : le->uintText) {
    uint64_t dv = 0;
    uint64_t dq = 0;
    if (ch == '?') {
      dq = (1ULL << bpd) - 1ULL;
    } else if (ch >= '0' && ch <= '9') {
      dv = static_cast<uint64_t>(ch - '0');
    } else if (ch >= 'a' && ch <= 'f') {
      dv = static_cast<uint64_t>(ch - 'a') + 10ULL;
    } else if (ch >= 'A' && ch <= 'F') {
      dv = static_cast<uint64_t>(ch - 'A') + 10ULL;
    }
    vb = (vb << bpd) | FeAPInt(workW, dv);
    qb = (qb << bpd) | FeAPInt(workW, dq);
  }
  valOut = vb.zextOrTrunc(targetW) & (~qb.zextOrTrunc(targetW));
  qMaskOut = qb.zextOrTrunc(targetW);
  return true;
}

bool compileScalarWildcardBitsPattern(
    Edition11Lowerer &low, const PatternAST *pat,
    const MatchTargetInfo11 &target, const ModuleLoweringEnv11 &env,
    std::vector<TernaryCube11> &cubesOut, std::unique_ptr<ExprAST> &condOut) {
  if (target.type.kind == SigType11::Kind::Enum) {
    low.addReq("NSX-8.3-006");
    low.diag().error("E4031", "sema", pat->loc,
                     "cannot match enum '" + target.type.typeName +
                         "' against bit-wildcard pattern",
                     "NSX-8.3-006");
    return false;
  }
  const ExprAST *le = pat->litExpr.get();
  FeAPInt val(target.width, 0);
  FeAPInt qMask(target.width, 0);
  if (le->kind == ExprAST::Kind::PatternBitsLit) {
    if (le->bitWidth != target.width) {
      low.diag().error("E4011", "sema", le->loc,
                       "pattern bit-string width (" +
                           std::to_string(le->bitWidth) +
                           ") does not match target width (" +
                           std::to_string(target.width) + ")",
                       "NSX-8.4-002");
      return false;
    }
    qMask = parseHexToFeAPInt(target.width, le->qMaskHex);
    val = parseHexToFeAPInt(target.width, le->hexVal) & (~qMask);
  } else if (!decodeNamedWildcardPattern(low, le, target.width, env, val,
                                         qMask)) {
    return false;
  }
  cubesOut = {TernaryCube11{target.width, val, qMask}};
  FeAPInt careMask = ~qMask;
  if (careMask.isZero()) {
    condOut = nullptr;
    return true;
  }
  auto masked = makeBinExpr(
      BinaryOpKind::BitAnd, target.makeRef(),
      Edition11Lowerer::makeBitsLitExpr(target.width, careMask, le->loc),
      le->loc);
  condOut = makeBinExpr(
      BinaryOpKind::Eq, std::move(masked),
      Edition11Lowerer::makeBitsLitExpr(target.width, val, le->loc), le->loc);
  return true;
}

template <typename CompileOneFn>
bool compileOrPatternList(const PatternAST *pat, CompileOneFn compileOne,
                          std::vector<TernaryCube11> &cubesOut,
                          std::unique_ptr<ExprAST> &condOut) {
  std::unique_ptr<ExprAST> orCond;
  bool hasUncond = false;
  for (const auto &sub : pat->items) {
    std::vector<TernaryCube11> subCubes;
    std::unique_ptr<ExprAST> subCond;
    if (!compileOne(sub.get(), subCubes, subCond))
      return false;
    for (auto &c : subCubes)
      cubesOut.push_back(std::move(c));
    if (!subCond) {
      hasUncond = true;
    } else if (!hasUncond) {
      orCond = orCond ? makeBinExpr(BinaryOpKind::LogOr, std::move(orCond),
                                    std::move(subCond), pat->loc)
                      : std::move(subCond);
    }
  }
  condOut = hasUncond ? nullptr : std::move(orCond);
  return true;
}

bool compileScalarPattern(Edition11Lowerer &low, const PatternAST *pat,
                          const MatchTargetInfo11 &target,
                          const ModuleLoweringEnv11 &env,
                          std::vector<TernaryCube11> &cubesOut,
                          std::unique_ptr<ExprAST> &condOut) {
  low.addReq("NSX-8.4-002");
  if (!pat || pat->kind == PatternAST::Kind::Error)
    return false;
  if (pat->kind == PatternAST::Kind::Wildcard) {
    cubesOut = {TernaryCube11{target.width, FeAPInt(target.width, 0),
                              FeAPInt::getAllOnes(target.width)}};
    condOut = nullptr;
    return true;
  }
  if (pat->kind == PatternAST::Kind::Tuple) {
    low.diag().error("E4031", "sema", pat->loc,
                     "tuple pattern cannot match a non-tuple target",
                     "NSX-8.4-002");
    return false;
  }
  if (pat->kind == PatternAST::Kind::Or) {
    return compileOrPatternList(
        pat,
        [&](const PatternAST *sub, std::vector<TernaryCube11> &sc,
            std::unique_ptr<ExprAST> &se) {
          return compileScalarPattern(low, sub, target, env, sc, se);
        },
        cubesOut, condOut);
  }
  if (pat->kind == PatternAST::Kind::Range) {
    FeAPInt lo(target.width, 0);
    FeAPInt hi(target.width, 0);
    if (!resolveScalarBoundValue(low, pat->rangeLo.get(), target, env, lo) ||
        !resolveScalarBoundValue(low, pat->rangeHi.get(), target, env, hi)) {
      return false;
    }
    if (hi.ult(lo)) {
      low.diag().error("E4031", "sema", pat->loc,
                       "match range lower bound exceeds upper bound",
                       "NSX-8.4-002");
      return false;
    }
    cubesOut = decomposeIntervalToCubes(target.width, lo, hi);
    auto ge = makeBinExpr(
        BinaryOpKind::Ge, target.makeRef(),
        Edition11Lowerer::makeBitsLitExpr(target.width, lo, pat->loc),
        pat->loc);
    auto le = makeBinExpr(
        BinaryOpKind::Le, target.makeRef(),
        Edition11Lowerer::makeBitsLitExpr(target.width, hi, pat->loc),
        pat->loc);
    condOut = makeBinExpr(BinaryOpKind::LogAnd, std::move(ge), std::move(le),
                          pat->loc);
    return true;
  }
  if (pat->kind == PatternAST::Kind::Literal && pat->litExpr &&
      (pat->litExpr->kind == ExprAST::Kind::PatternBitsLit ||
       (pat->litExpr->kind == ExprAST::Kind::NamedBitsLit &&
        pat->litExpr->hasWildcardQ))) {
    return compileScalarWildcardBitsPattern(low, pat, target, env, cubesOut,
                                            condOut);
  }
  FeAPInt exactVal(target.width, 0);
  if (!resolveScalarBoundValue(low, pat, target, env, exactVal))
    return false;
  cubesOut = {TernaryCube11{target.width, exactVal, FeAPInt(target.width, 0)}};
  condOut = makeBinExpr(
      BinaryOpKind::Eq, target.makeRef(),
      Edition11Lowerer::makeBitsLitExpr(target.width, exactVal, pat->loc),
      pat->loc);
  return true;
}

bool compilePatternForTargets(Edition11Lowerer &low, const PatternAST *pat,
                              const std::vector<MatchTargetInfo11> &targets,
                              const ModuleLoweringEnv11 &env,
                              std::vector<TernaryCube11> &cubesOut,
                              std::unique_ptr<ExprAST> &condOut) {
  if (!pat || pat->kind == PatternAST::Kind::Error)
    return false;
  if (targets.size() == 1)
    return compileScalarPattern(low, pat, targets[0], env, cubesOut, condOut);

  if (pat->kind == PatternAST::Kind::Wildcard) {
    unsigned totalW = 0;
    for (const auto &t : targets)
      totalW += t.width;
    cubesOut = {TernaryCube11{totalW, FeAPInt(totalW, 0),
                              FeAPInt::getAllOnes(totalW)}};
    condOut = nullptr;
    return true;
  }
  if (pat->kind == PatternAST::Kind::Or) {
    return compileOrPatternList(
        pat,
        [&](const PatternAST *sub, std::vector<TernaryCube11> &sc,
            std::unique_ptr<ExprAST> &se) {
          return compilePatternForTargets(low, sub, targets, env, sc, se);
        },
        cubesOut, condOut);
  }
  if (pat->kind != PatternAST::Kind::Tuple ||
      pat->items.size() != targets.size()) {
    low.addReq("NSX-8.4-002");
    low.diag().error("E4031", "sema", pat->loc,
                     "expected " + std::to_string(targets.size()) +
                         "-element tuple pattern in 'match'",
                     "NSX-8.4-002");
    return false;
  }
  std::vector<TernaryCube11> accCubes;
  std::unique_ptr<ExprAST> andCond;
  for (size_t j = 0; j < targets.size(); ++j) {
    std::vector<TernaryCube11> elemCubes;
    std::unique_ptr<ExprAST> elemCond;
    if (!compileScalarPattern(low, pat->items[j].get(), targets[j], env,
                              elemCubes, elemCond)) {
      return false;
    }
    accCubes = (j == 0) ? std::move(elemCubes)
                        : cartesianConcatCubes(accCubes, elemCubes);
    if (elemCond) {
      andCond = andCond ? makeBinExpr(BinaryOpKind::LogAnd, std::move(andCond),
                                      std::move(elemCond), pat->loc)
                        : std::move(elemCond);
    }
  }
  cubesOut = std::move(accCubes);
  condOut = std::move(andCond);
  return true;
}

std::vector<TernaryCube11>
buildValidDomainCubes(Edition11Lowerer &low,
                      const std::vector<MatchTargetInfo11> &targets) {
  std::vector<TernaryCube11> dom;
  for (size_t j = 0; j < targets.size(); ++j) {
    std::vector<TernaryCube11> comp;
    const auto &t = targets[j];
    if (t.type.kind == SigType11::Kind::Enum) {
      auto eit = low.enums().find(t.type.typeName);
      if (eit != low.enums().end()) {
        for (const auto &kv : eit->second.variants) {
          comp.push_back(TernaryCube11{t.width, kv.second.zextOrTrunc(t.width),
                                       FeAPInt(t.width, 0)});
        }
      }
    } else {
      comp.push_back(TernaryCube11{t.width, FeAPInt(t.width, 0),
                                   FeAPInt::getAllOnes(t.width)});
    }
    dom = (j == 0) ? std::move(comp) : cartesianConcatCubes(dom, comp);
  }
  return dom;
}

bool verifyMatchExhaustiveDomain(
    Edition11Lowerer &low, const SourceLoc &matchLoc,
    const std::vector<MatchTargetInfo11> &targets,
    const std::vector<TernaryCube11> &coveredSoFar) {
  low.addReq("NSX-8.4-004");
  for (const auto &t : targets) {
    if (t.type.kind == SigType11::Kind::UnsizedInt) {
      low.diag().error("E4032", "sema", matchLoc,
                       "'#[exhaustive]' requires sized bit-vector or enum "
                       "match target",
                       "NSX-8.4-004");
      return false;
    }
  }
  auto domainCubes = buildValidDomainCubes(low, targets);
  FeAPInt witness(1, 0);
  for (const auto &dc : domainCubes) {
    if (!isCubeCoveredBy(dc, coveredSoFar, &witness)) {
      low.diag().error("E4032", "sema", matchLoc,
                       "non-exhaustive '#[exhaustive] match': missing value 0x" +
                           apIntToHex(witness) + " before trailing '_'",
                       "NSX-8.4-004");
      return false;
    }
  }
  return true;
}

struct MatchArmAnalysis11 {
  bool isExhaustive = false;
  bool hasOverlap = false;
  std::vector<CompiledPatternArm11> arms;
};

// @req NSX-8.4-003
bool verifyMatchWildcardPlacement(
    Edition11Lowerer &low, const SourceLoc &matchLoc,
    const std::vector<const PatternAST *> &rawPatterns) {
  low.addReq("NSX-8.4-003");
  if (rawPatterns.empty()) {
    low.diag().error("E4032", "sema", matchLoc,
                     "'match' must have at least one arm ending with '_'",
                     "NSX-8.4-003");
    return false;
  }
  for (size_t i = 0; i + 1 < rawPatterns.size(); ++i) {
    if (patternContainsTopWildcard(rawPatterns[i])) {
      low.diag().error("E4032", "sema", rawPatterns[i]->loc,
                       "wildcard '_' arm must be the final arm in 'match'",
                       "NSX-8.4-003");
      return false;
    }
  }
  const PatternAST *lastPat = rawPatterns.back();
  if (!patternContainsTopWildcard(lastPat)) {
    low.diag().error("E4032", "sema", lastPat ? lastPat->loc : matchLoc,
                     "final arm of 'match' must be wildcard '_'",
                     "NSX-8.4-003");
    return false;
  }
  return true;
}

bool anyCubeOverlapsSet(const std::vector<TernaryCube11> &armCubes,
                        const std::vector<TernaryCube11> &coveredSoFar) {
  for (const auto &c : armCubes) {
    for (const auto &prev : coveredSoFar) {
      if (cubesOverlap(c, prev))
        return true;
    }
  }
  return false;
}

bool allCubesCoveredBySet(const std::vector<TernaryCube11> &armCubes,
                          const std::vector<TernaryCube11> &coveredSoFar) {
  return !armCubes.empty() &&
         std::all_of(armCubes.begin(), armCubes.end(),
                     [&](const TernaryCube11 &c) {
                       return isCubeCoveredBy(c, coveredSoFar, nullptr);
                     });
}

// @req NSX-8.4-003
// @req NSX-8.4-004
// @req NSX-8.4-005
// @req NSX-8.4-006
bool analyzeMatchArms(Edition11Lowerer &low, const SourceLoc &matchLoc,
                      const std::vector<MatchTargetInfo11> &targets,
                      const std::vector<const PatternAST *> &rawPatterns,
                      ModuleLoweringEnv11 &env, MatchArmAnalysis11 &resOut) {
  if (!verifyMatchWildcardPlacement(low, matchLoc, rawPatterns))
    return false;

  resOut.arms.clear();
  resOut.arms.reserve(rawPatterns.size());
  for (size_t i = 0; i < rawPatterns.size(); ++i) {
    CompiledPatternArm11 ca;
    ca.loc = rawPatterns[i]->loc;
    ca.isCatchAll = (i + 1 == rawPatterns.size());
    ca.isBareWildcard =
        (rawPatterns[i]->kind == PatternAST::Kind::Wildcard) ||
        (rawPatterns[i]->kind == PatternAST::Kind::Tuple &&
         patternContainsTopWildcard(rawPatterns[i]));
    if (!compilePatternForTargets(low, rawPatterns[i], targets, env, ca.cubes,
                                  ca.condExpr)) {
      return false;
    }
    resOut.arms.push_back(std::move(ca));
  }

  resOut.hasOverlap = false;
  std::vector<TernaryCube11> coveredSoFar;
  for (size_t i = 0; i + 1 < resOut.arms.size(); ++i) {
    if (!resOut.hasOverlap &&
        anyCubeOverlapsSet(resOut.arms[i].cubes, coveredSoFar)) {
      resOut.hasOverlap = true;
    }
    if (allCubesCoveredBySet(resOut.arms[i].cubes, coveredSoFar)) {
      low.addReq("NSX-8.4-005");
      low.diag().error("E4032", "sema", resOut.arms[i].loc,
                       "unreachable 'match' arm (completely covered by "
                       "preceding arms)",
                       "NSX-8.4-005");
      return false;
    }
    for (const auto &c : resOut.arms[i].cubes)
      coveredSoFar.push_back(c);
  }
  low.addReq("NSX-8.4-005");
  low.addReq("NSX-8.4-006");
  return !resOut.isExhaustive ||
         verifyMatchExhaustiveDomain(low, matchLoc, targets, coveredSoFar);
}

bool prepareMatchTargets(Edition11Lowerer &low,
                         const std::vector<std::unique_ptr<ExprAST>> &rawTargets,
                         ModuleLoweringEnv11 &env, bool bindToWires,
                         std::vector<MatchTargetInfo11> &targetsOut,
                         std::vector<std::unique_ptr<StmtAST>> &bindStmtsOut) {
  for (const auto &rawTarget : rawTargets) {
    auto lt = low.lowerExpr(rawTarget.get(), env);
    if (!lt.expr || lt.expr->kind == ExprAST::Kind::Error)
      return false;
    unsigned w = lt.type.width;
    if (w == 0) {
      FeAPInt cv(256, 0);
      w = low.evalConstIntVal(rawTarget.get(), env.consts, cv)
              ? std::max(1U, cv.getActiveBits())
              : 32U;
    }
    MatchTargetInfo11 ti;
    ti.type = lt.type;
    ti.width = std::max(1U, w);
    ti.loc = rawTarget->loc;
    bool isTrivialPure =
        (lt.expr->kind == ExprAST::Kind::UIntLit ||
         lt.expr->kind == ExprAST::Kind::BitsLit);
    if (bindToWires && !isTrivialPure) {
      ti.wireName =
          low.allocateHelperWire(env, "nsx11_mt", ti.width, ti.loc);
      auto asn = std::make_unique<StmtAST>();
      asn->kind = StmtAST::Kind::Assign;
      asn->loc = ti.loc;
      asn->lhsName = ti.wireName;
      asn->lhsLoc = ti.loc;
      asn->lhsExpr = Edition11Lowerer::makeIdentExpr(ti.wireName, ti.loc);
      asn->opLoc = ti.loc;
      asn->isSync = false;
      asn->rhs = std::move(lt.expr);
      bindStmtsOut.push_back(std::move(asn));
    } else {
      ti.directExpr = std::move(lt.expr);
    }
    targetsOut.push_back(std::move(ti));
  }
  return true;
}

std::unique_ptr<ExprAST>
buildNestedMatchCondExpr(std::vector<CompiledPatternArm11> &compArms,
                         std::vector<LoweredExprResult11> &armBodies) {
  std::unique_ptr<ExprAST> acc = std::move(armBodies.back().expr);
  for (size_t rev = compArms.size() - 1; rev > 0; --rev) {
    size_t idx = rev - 1;
    if (!compArms[idx].condExpr)
      continue;
    auto condNode = std::make_unique<ExprAST>();
    condNode->kind = ExprAST::Kind::Cond;
    condNode->loc = compArms[idx].loc;
    condNode->children.push_back(std::move(compArms[idx].condExpr));
    condNode->children.push_back(std::move(armBodies[idx].expr));
    condNode->children.push_back(std::move(acc));
    acc = std::move(condNode);
  }
  return acc;
}

bool lowerMatchExprArmBodies(Edition11Lowerer &low,
                             const std::vector<MatchExprArmAST> &arms,
                             ModuleLoweringEnv11 &env,
                             std::vector<LoweredExprResult11> &armBodiesOut,
                             SigType11 &resultTypeOut) {
  armBodiesOut.reserve(arms.size());
  unsigned maxWidth = 0;
  for (size_t i = 0; i < arms.size(); ++i) {
    auto lb = low.lowerExpr(arms[i].body.get(), env);
    if (i == 0) {
      resultTypeOut = lb.type;
    } else if (!low.checkTypeCompatibility(resultTypeOut, lb.type,
                                           arms[i].body->loc,
                                           "in 'match' expression arms")) {
      return false;
    }
    if (resultTypeOut.kind == SigType11::Kind::UnsizedInt &&
        lb.type.kind == SigType11::Kind::Bits) {
      resultTypeOut = lb.type;
    }
    maxWidth = std::max(maxWidth, lb.type.width);
    armBodiesOut.push_back(std::move(lb));
  }
  if (resultTypeOut.width == 0 && maxWidth > 0)
    resultTypeOut.width = maxWidth;
  return true;
}

} // namespace

// @req NSX-8.4-001
// @req NSX-8.4-006
LoweredExprResult11 Edition11Lowerer::lowerMatchExpr(const ExprAST *e,
                                                     ModuleLoweringEnv11 &env) {
  addReq("NSX-8.4-001");
  bool isExhaustive = false;
  if (!validateMatchAttributes(*this, e->attrs, isExhaustive))
    return {makeIdentExpr("<invalid>", e->loc), {}};

  bool canHoist = env.allowHoistMatchStmts;
  if (!canHoist) {
    for (const auto &t : e->children) {
      if (exprMayHaveSideEffect(t.get())) {
        diag_.error("E4032", "sema", t->loc,
                    "side-effecting 'match' target is not permitted inside a "
                    "loop/selection guard expression",
                    "NSX-8.4-001");
        return {makeIdentExpr("<invalid>", e->loc), {}};
      }
    }
  }

  std::vector<MatchTargetInfo11> targets;
  std::vector<std::unique_ptr<StmtAST>> bindStmts;
  if (!prepareMatchTargets(*this, e->children, env, canHoist, targets,
                           bindStmts)) {
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }

  std::vector<const PatternAST *> rawPats;
  rawPats.reserve(e->matchArms.size());
  for (const auto &arm : e->matchArms)
    rawPats.push_back(arm.pattern.get());

  MatchArmAnalysis11 analysis;
  analysis.isExhaustive = isExhaustive;
  if (!analyzeMatchArms(*this, e->loc, targets, rawPats, env, analysis))
    return {makeIdentExpr("<invalid>", e->loc), {}};
  auto &compArms = analysis.arms;

  std::vector<LoweredExprResult11> armBodies;
  SigType11 resultType;
  if (!lowerMatchExprArmBodies(*this, e->matchArms, env, armBodies,
                               resultType)) {
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }

  for (auto &bs : bindStmts)
    env.pendingPreStmts.push_back(std::move(bs));

  if (!canHoist || compArms.size() == 1 || resultType.width == 0) {
    return {buildNestedMatchCondExpr(compArms, armBodies), resultType};
  }

  std::string resWire =
      allocateHelperWire(env, "nsx11_mr", resultType.width, e->loc);
  auto makeResAssign = [&](std::unique_ptr<ExprAST> val, const SourceLoc &loc) {
    auto asn = std::make_unique<StmtAST>();
    asn->kind = StmtAST::Kind::Assign;
    asn->loc = loc;
    asn->lhsName = resWire;
    asn->lhsLoc = loc;
    asn->lhsExpr = makeIdentExpr(resWire, loc);
    asn->opLoc = loc;
    asn->isSync = false;
    asn->rhs = std::move(val);
    return asn;
  };

  auto sel = std::make_unique<StmtAST>();
  sel->kind = analysis.hasOverlap ? StmtAST::Kind::Alt : StmtAST::Kind::Any;
  sel->loc = e->loc;
  for (size_t i = 0; i + 1 < compArms.size(); ++i) {
    GuardedBranchAST gb;
    gb.loc = compArms[i].loc;
    gb.cond = compArms[i].condExpr
                  ? std::move(compArms[i].condExpr)
                  : makeBitsLitExpr(1, FeAPInt(1, 1), compArms[i].loc);
    gb.body = makeResAssign(std::move(armBodies[i].expr), compArms[i].loc);
    sel->branches.push_back(std::move(gb));
  }
  sel->elseBranch =
      makeResAssign(std::move(armBodies.back().expr), compArms.back().loc);
  env.pendingPreStmts.push_back(std::move(sel));

  return {makeIdentExpr(resWire, e->loc), resultType};
}

// @req NSX-8.4-001
// @req NSX-8.4-006
// @req NSX-8.4-007
void Edition11Lowerer::lowerMatchStmt(
    const StmtAST *st, ModuleLoweringEnv11 &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  addReq("NSX-8.4-001");
  addReq("NSX-8.4-007");
  bool isExhaustive = false;
  if (!validateMatchAttributes(*this, st->attrs, isExhaustive))
    return;

  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);

  std::vector<MatchTargetInfo11> targets;
  std::vector<std::unique_ptr<StmtAST>> bindStmts;
  if (!prepareMatchTargets(*this, st->matchTargets, env, /*bindToWires=*/true,
                           targets, bindStmts)) {
    std::swap(preBefore, env.pendingPreStmts);
    return;
  }
  std::vector<std::unique_ptr<StmtAST>> targetPre;
  std::swap(targetPre, env.pendingPreStmts);

  std::vector<const PatternAST *> rawPats;
  rawPats.reserve(st->matchArms.size());
  for (const auto &arm : st->matchArms)
    rawPats.push_back(arm.pattern.get());

  MatchArmAnalysis11 analysis;
  analysis.isExhaustive = isExhaustive;
  if (!analyzeMatchArms(*this, st->loc, targets, rawPats, env, analysis)) {
    std::swap(preBefore, env.pendingPreStmts);
    return;
  }
  auto &compArms = analysis.arms;
  bool hasOverlap = analysis.hasOverlap;

  std::unique_ptr<StmtAST> coreStmt;
  if (compArms.size() == 1) {
    coreStmt = lowerSingleBranchStmt(st->matchArms[0].body.get(), env);
  } else {
    auto sel = std::make_unique<StmtAST>();
    sel->kind = hasOverlap ? StmtAST::Kind::Alt : StmtAST::Kind::Any;
    sel->loc = st->loc;
    for (size_t i = 0; i + 1 < compArms.size(); ++i) {
      GuardedBranchAST gb;
      gb.loc = compArms[i].loc;
      gb.cond = compArms[i].condExpr
                    ? std::move(compArms[i].condExpr)
                    : makeBitsLitExpr(1, FeAPInt(1, 1), compArms[i].loc);
      gb.body = lowerSingleBranchStmt(st->matchArms[i].body.get(), env);
      sel->branches.push_back(std::move(gb));
    }
    sel->elseBranch = lowerSingleBranchStmt(st->matchArms.back().body.get(), env);
    coreStmt = std::move(sel);
  }

  std::swap(preBefore, env.pendingPreStmts);

  if (targetPre.empty() && bindStmts.empty()) {
    if (coreStmt)
      out.push_back(std::move(coreStmt));
    return;
  }
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = st->loc;
  for (auto &ps : targetPre)
    blk->stmts.push_back(std::move(ps));
  for (auto &bs : bindStmts)
    blk->stmts.push_back(std::move(bs));
  if (coreStmt)
    blk->stmts.push_back(std::move(coreStmt));
  out.push_back(std::move(blk));
}

} // namespace nsx::fe::ed11_detail
