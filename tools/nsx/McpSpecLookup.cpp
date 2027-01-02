// SPDX-License-Identifier: Apache-2.0
#include "McpSpecLookup.h"

#include "llvm/ADT/DenseMap.h" // IWYU pragma: keep
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::cli {

namespace {

#include "GeneratedSpecDb.inc" // IWYU pragma: keep

struct SpecLookupQuery {
  std::string id;
  std::string query;
  std::vector<std::string> queryTokens;
  std::string category;
  std::string section;
  int64_t limit = 20;
};

struct NormalizedSpecEntry {
  const EmbeddedSpecEntry *raw = nullptr;
  std::string idLower;
  std::string sectionLower;
  std::string tagLower;
  std::string textLower;
  std::string exampleCaseLower;
  std::string exampleSnippetLower;
  std::string searchKeywordsLower;
};

struct ScoredEntry {
  const EmbeddedSpecEntry *entry = nullptr;
  int matchedTokens = 0;
  int score = 0;
};

std::string toAsciiLower(std::string_view text) {
  std::string out(text);
  for (char &ch : out) {
    auto uch = static_cast<unsigned char>(ch);
    ch = static_cast<char>(std::tolower(uch));
  }
  return out;
}

std::string toAsciiUpper(std::string_view text) {
  std::string out(text);
  for (char &ch : out) {
    auto uch = static_cast<unsigned char>(ch);
    ch = static_cast<char>(std::toupper(uch));
  }
  return out;
}

std::vector<std::string> splitQueryTokens(std::string_view raw) {
  std::vector<std::string> tokens;
  size_t i = 0;
  while (i < raw.size()) {
    while (i < raw.size() &&
           std::isspace(static_cast<unsigned char>(raw[i])) != 0) {
      ++i;
    }
    size_t start = i;
    while (i < raw.size() &&
           std::isspace(static_cast<unsigned char>(raw[i])) == 0) {
      ++i;
    }
    if (i > start)
      tokens.push_back(toAsciiLower(raw.substr(start, i - start)));
  }
  return tokens;
}

bool readOptionalStringField(const llvm::json::Object &obj,
                             std::string_view key, std::string &out,
                             std::string &errOut) {
  const llvm::json::Value *val = obj.get(key);
  if (val == nullptr || val->kind() == llvm::json::Value::Null)
    return true;
  if (auto strOpt = val->getAsString()) {
    out = std::string(*strOpt);
    return true;
  }
  errOut = "parameter '" + std::string(key) + "' must be a string";
  return false;
}

bool isKnownSpecLookupKey(std::string_view key) {
  return key == "id" || key == "query" || key == "category" ||
         key == "section" || key == "limit";
}

bool validateCategoryAndLimit(const llvm::json::Object &args,
                              SpecLookupQuery &out, std::string &errOut) {
  if (!out.category.empty()) {
    out.category = toAsciiUpper(out.category);
    if (out.category != "NSX" && out.category != "EBNF" &&
        out.category != "CLI") {
      errOut = "invalid 'category' '" + out.category +
               "' (expected 'NSX', 'EBNF', or 'CLI')";
      return false;
    }
  }
  const llvm::json::Value *limVal = args.get("limit");
  if (limVal == nullptr || limVal->kind() == llvm::json::Value::Null)
    return true;
  auto intOpt = limVal->getAsInteger();
  if (!intOpt || *intOpt < 1 || *intOpt > 1000) {
    errOut = "parameter 'limit' must be an integer between 1 and 1000";
    return false;
  }
  out.limit = *intOpt;
  return true;
}

const std::vector<NormalizedSpecEntry> &getNormalizedCatalog() {
  static const std::vector<NormalizedSpecEntry> kNormalized = [] {
    std::vector<NormalizedSpecEntry> vec;
    vec.reserve(kEmbeddedSpecEntryCount);
    for (const EmbeddedSpecEntry &e : kEmbeddedSpecEntries) {
      vec.push_back(NormalizedSpecEntry{
          &e,
          toAsciiLower(e.id),
          toAsciiLower(e.section),
          toAsciiLower(e.tag),
          toAsciiLower(e.text),
          toAsciiLower(e.exampleCase),
          toAsciiLower(e.exampleSnippet),
          toAsciiLower(e.searchKeywords),
      });
    }
    return vec;
  }();
  return kNormalized;
}

bool parseSpecLookupArgs(const llvm::json::Object &args, SpecLookupQuery &out,
                         std::string &errOut) {
  for (const auto &kv : args) {
    std::string k = kv.first.str();
    if (!isKnownSpecLookupKey(k)) {
      errOut = "unknown parameter '" + k + "' for nsx_spec_lookup";
      return false;
    }
  }
  if (!readOptionalStringField(args, "id", out.id, errOut) ||
      !readOptionalStringField(args, "query", out.query, errOut) ||
      !readOptionalStringField(args, "category", out.category, errOut) ||
      !readOptionalStringField(args, "section", out.section, errOut)) {
    return false;
  }
  static constexpr size_t kMaxQueryBytes = 1024;
  static constexpr size_t kMaxQueryTokens = 32;
  if (out.query.size() > kMaxQueryBytes) {
    errOut = "parameter 'query' exceeds maximum length of 1024 bytes";
    return false;
  }
  out.queryTokens = splitQueryTokens(out.query);
  if (out.queryTokens.size() > kMaxQueryTokens) {
    errOut = "parameter 'query' exceeds maximum of 32 search tokens";
    return false;
  }
  return validateCategoryAndLimit(args, out, errOut);
}

bool matchesIdFilter(const EmbeddedSpecEntry &e, std::string_view wantUpper) {
  if (wantUpper.empty())
    return true;
  std::string entryId(e.id);
  if (entryId == wantUpper)
    return true;
  return ("NSX-" + std::string(wantUpper)) == entryId ||
         ("CLI-" + std::string(wantUpper)) == entryId ||
         ("EBNF-" + std::string(wantUpper)) == entryId;
}

bool matchesSectionFilter(const NormalizedSpecEntry &ne,
                          std::string_view secLower) {
  if (secLower.empty())
    return true;
  if (ne.sectionLower.find(secLower) != std::string::npos)
    return true;
  std::string prefixNsx = "nsx-" + std::string(secLower) + "-";
  std::string prefixCli = "cli-" + std::string(secLower) + "-";
  return ne.idLower.rfind(prefixNsx, 0) == 0 ||
         ne.idLower.rfind(prefixCli, 0) == 0;
}

bool matchesSearchKeyword(std::string_view keywords, std::string_view tok) {
  if (keywords.empty() || tok.empty())
    return false;
  size_t pos = 0;
  while (pos < keywords.size()) {
    while (pos < keywords.size() && keywords[pos] == ' ')
      ++pos;
    if (pos >= keywords.size())
      break;
    size_t end = keywords.find(' ', pos);
    if (end == std::string_view::npos)
      end = keywords.size();
    std::string_view word = keywords.substr(pos, end - pos);
    if (word == tok || (tok.size() >= 4U && word.rfind(tok, 0) == 0))
      return true;
    pos = end;
  }
  return false;
}

int scoreAtomicToken(const NormalizedSpecEntry &ne, std::string_view tok) {
  int pts = 0;
  if (ne.idLower == tok)
    pts += 1000;
  else if (ne.idLower.find(tok) != std::string::npos)
    pts += 200;

  if (ne.sectionLower.find(tok) != std::string::npos)
    pts += 60;
  if (ne.tagLower.find(tok) != std::string::npos)
    pts += 25;
  if (ne.textLower.find(tok) != std::string::npos)
    pts += 40;
  if (matchesSearchKeyword(ne.searchKeywordsLower, tok))
    pts += 35;
  if (ne.exampleCaseLower.find(tok) != std::string::npos ||
      ne.exampleSnippetLower.find(tok) != std::string::npos) {
    pts += 15;
  }
  return pts;
}

int scoreSingleToken(const NormalizedSpecEntry &ne, std::string_view tok) {
  int direct = scoreAtomicToken(ne, tok);
  if (direct > 0 || tok.size() < 3U || tok.front() == '-' ||
      tok.find('-') == std::string_view::npos) {
    return direct;
  }
  int sum = 0;
  size_t pos = 0;
  while (pos < tok.size()) {
    size_t dash = tok.find('-', pos);
    std::string_view part = (dash == std::string_view::npos)
                                ? tok.substr(pos)
                                : tok.substr(pos, dash - pos);
    if (!part.empty()) {
      int partScore = scoreAtomicToken(ne, part);
      if (partScore == 0)
        return 0;
      sum += partScore;
    }
    if (dash == std::string_view::npos)
      break;
    pos = dash + 1U;
  }
  return sum / 2;
}

ScoredEntry scoreEntryAgainstTokens(const NormalizedSpecEntry &ne,
                                    const std::vector<std::string> &tokens) {
  if (tokens.empty())
    return {ne.raw, 0, 1};
  int matched = 0;
  int totalScore = 0;
  for (const auto &tok : tokens) {
    int s = scoreSingleToken(ne, tok);
    if (s > 0) {
      ++matched;
      totalScore += s;
    }
  }
  return {ne.raw, matched, totalScore};
}

void sortScoredEntries(std::vector<ScoredEntry> &entries) {
  std::stable_sort(entries.begin(), entries.end(),
                   [](const ScoredEntry &lhs, const ScoredEntry &rhs) {
                     if (lhs.matchedTokens != rhs.matchedTokens)
                       return lhs.matchedTokens > rhs.matchedTokens;
                     return lhs.score > rhs.score;
                   });
}

std::vector<const EmbeddedSpecEntry *>
collectMatchingEntries(const SpecLookupQuery &q) {
  std::string idUpper = toAsciiUpper(q.id);
  std::string secLower = toAsciiLower(q.section);
  const std::vector<std::string> &tokens = q.queryTokens;

  std::vector<ScoredEntry> allMatches;
  bool anyFullMatch = false;
  for (const NormalizedSpecEntry &ne : getNormalizedCatalog()) {
    const EmbeddedSpecEntry &e = *ne.raw;
    if (!q.category.empty() && q.category != e.category)
      continue;
    if (!matchesIdFilter(e, idUpper) || !matchesSectionFilter(ne, secLower))
      continue;
    ScoredEntry scored = scoreEntryAgainstTokens(ne, tokens);
    if (tokens.empty() || scored.matchedTokens > 0) {
      if (static_cast<size_t>(scored.matchedTokens) == tokens.size())
        anyFullMatch = true;
      allMatches.push_back(scored);
    }
  }

  std::vector<ScoredEntry> filtered;
  for (const auto &item : allMatches) {
    if (tokens.empty() || !anyFullMatch ||
        static_cast<size_t>(item.matchedTokens) == tokens.size()) {
      filtered.push_back(item);
    }
  }
  if (!tokens.empty())
    sortScoredEntries(filtered);

  std::vector<const EmbeddedSpecEntry *> result;
  result.reserve(filtered.size());
  for (const auto &s : filtered)
    result.push_back(s.entry);
  return result;
}

llvm::json::Object entryToJson(const EmbeddedSpecEntry &e) {
  llvm::json::Object obj;
  obj["id"] = e.id;
  obj["category"] = e.category;
  obj["document"] = e.document;
  obj["line"] = e.line;
  obj["section"] = e.section;
  obj["tag"] = e.tag;
  obj["text"] = e.text;
  obj["example_case"] = e.exampleCase;
  obj["example_snippet"] = e.exampleSnippet;
  return obj;
}

} // namespace

size_t getEmbeddedSpecCatalogCount() { return kEmbeddedSpecEntryCount; }

// @req CLI-1.9-002
llvm::json::Object buildSpecLookupToolSchema() {
  llvm::json::Object props;
  props["id"] = llvm::json::Object{
      {"type", "string"},
      {"description",
       "Exact specification requirement ID (e.g. 'NSX-5.3-017', 'EBNF-001', "
       "'CLI-1.9-001')."},
  };
  props["query"] = llvm::json::Object{
      {"type", "string"},
      {"description",
       "Whitespace-separated search keywords across requirement IDs, section "
       "titles, normative Japanese specification text, EBNF grammar rules, "
       "and compliance test examples."},
  };
  props["category"] = llvm::json::Object{
      {"type", "string"},
      {"enum", llvm::json::Array{"NSX", "EBNF", "CLI"}},
      {"description", "Optional specification category filter."},
  };
  props["section"] = llvm::json::Object{
      {"type", "string"},
      {"description",
       "Optional section number or heading substring filter (e.g. '5.3', "
       "'1.9', 'B.1')."},
  };
  props["limit"] = llvm::json::Object{
      {"type", "integer"},
      {"minimum", 1},
      {"maximum", 1000},
      {"default", 20},
      {"description", "Maximum number of specification items to return."},
  };

  return llvm::json::Object{
      {"name", "nsx_spec_lookup"},
      {"description",
       "Search the embedded NSX 1.0 specification catalog (all NSX-*, EBNF-*, "
       "and CLI-* normative rules and grammar productions) with zero external "
       "file dependencies."},
      {"inputSchema",
       llvm::json::Object{
           {"type", "object"},
           {"properties", std::move(props)},
           {"additionalProperties", false},
       }},
  };
}

// @req CLI-1.9-002
// @req CLI-1.9-004
bool runSpecLookupTool(const llvm::json::Object &args,
                       llvm::json::Object &resultOut,
                       std::string &invalidParamsErrOut) {
  SpecLookupQuery query;
  if (!parseSpecLookupArgs(args, query, invalidParamsErrOut))
    return false;

  std::vector<const EmbeddedSpecEntry *> matches =
      collectMatchingEntries(query);
  size_t count =
      std::min(matches.size(), static_cast<size_t>(std::max<int64_t>(1, query.limit)));

  llvm::json::Array items;
  items.reserve(count);
  for (size_t i = 0; i < count; ++i)
    items.push_back(entryToJson(*matches[i]));

  resultOut = llvm::json::Object{};
  resultOut["schema_version"] = "1.0";
  resultOut["catalog_total"] = static_cast<int64_t>(kEmbeddedSpecEntryCount);
  resultOut["total_matches"] = static_cast<int64_t>(matches.size());
  resultOut["returned_count"] = static_cast<int64_t>(items.size());
  resultOut["items"] = std::move(items);
  return true;
}

} // namespace nsx::cli
