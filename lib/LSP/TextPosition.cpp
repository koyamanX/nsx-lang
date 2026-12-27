// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/TextPosition.h"

#include "nsx/LSP/Json.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility> // IWYU pragma: keep

namespace nsx::lsp {

namespace {

struct LineByteSlice {
  size_t begin = 0;
  size_t end = 0;
  bool found = false;
  bool hasLeadingBom = false;
};

bool startsWithUtf8Bom(std::string_view text) {
  return text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEFU &&
         static_cast<unsigned char>(text[1]) == 0xBBU &&
         static_cast<unsigned char>(text[2]) == 0xBFU;
}

void decodeUtf8Step(std::string_view text, size_t pos, size_t &byteStepOut,
                    int &utf16UnitsOut) {
  auto b0 = static_cast<unsigned char>(text[pos]);
  if (b0 < 0x80U) {
    byteStepOut = 1;
    utf16UnitsOut = 1;
    return;
  }
  if ((b0 & 0xE0U) == 0xC0U && pos + 2 <= text.size()) {
    byteStepOut = 2;
    utf16UnitsOut = 1;
    return;
  }
  if ((b0 & 0xF0U) == 0xE0U && pos + 3 <= text.size()) {
    byteStepOut = 3;
    utf16UnitsOut = 1;
    return;
  }
  if ((b0 & 0xF8U) == 0xF0U && pos + 4 <= text.size()) {
    byteStepOut = 4;
    utf16UnitsOut = 2;
    return;
  }
  byteStepOut = 1;
  utf16UnitsOut = 1;
}

LineByteSlice findZeroBasedLine(std::string_view docText, int targetLine0) {
  LineByteSlice res;
  if (targetLine0 < 0)
    return res;

  size_t pos = 0;
  int curLine = 0;
  while (pos < docText.size() && curLine < targetLine0) {
    char c = docText[pos++];
    if (c == '\r') {
      if (pos < docText.size() && docText[pos] == '\n')
        ++pos;
      ++curLine;
    } else if (c == '\n') {
      ++curLine;
    }
  }
  if (curLine < targetLine0) {
    res.begin = docText.size();
    res.end = docText.size();
    return res;
  }

  size_t end = pos;
  while (end < docText.size() && docText[end] != '\n' && docText[end] != '\r')
    ++end;

  res.begin = pos;
  res.end = end;
  res.found = true;
  res.hasLeadingBom = (targetLine0 == 0 && startsWithUtf8Bom(docText));
  return res;
}

} // namespace

bool lspRangesOverlap(const LspRange &a, const LspRange &b) {
  return !(a.end < b.start || b.end < a.start);
}

LspRange mergeLspRanges(const LspRange &a, const LspRange &b) {
  return LspRange{
      a.start <= b.start ? a.start : b.start,
      b.end <= a.end ? a.end : b.end,
  };
}

JsonValue lspPositionToJson(const LspPosition &pos) {
  return JsonValue::object({
      {"line", pos.line},
      {"character", pos.character},
  });
}

JsonValue lspRangeToJson(const LspRange &range) {
  return JsonValue::object({
      {"start", lspPositionToJson(range.start)},
      {"end", lspPositionToJson(range.end)},
  });
}

JsonValue lspLocationToJson(std::string_view uri, const LspRange &range) {
  return JsonValue::object({
      {"uri", std::string(uri)},
      {"range", lspRangeToJson(range)},
  });
}

JsonValue lspTextEditToJson(const LspRange &range, std::string_view newText) {
  return JsonValue::object({
      {"range", lspRangeToJson(range)},
      {"newText", std::string(newText)},
  });
}

bool parseLspPosition(const JsonValue &obj, LspPosition &out) {
  if (!obj.isObject())
    return false;
  const JsonValue *ln = obj.find("line");
  const JsonValue *ch = obj.find("character");
  if (!ln || !ch || !ln->isNumber() || !ch->isNumber())
    return false;
  out.line = std::max(0, static_cast<int>(ln->asInt()));
  out.character = std::max(0, static_cast<int>(ch->asInt()));
  return true;
}

bool parseLspRange(const JsonValue &obj, LspRange &out) {
  if (!obj.isObject())
    return false;
  const JsonValue *st = obj.find("start");
  const JsonValue *en = obj.find("end");
  if (!st || !en)
    return false;
  return parseLspPosition(*st, out.start) && parseLspPosition(*en, out.end);
}

LspPosition nsxToLspPosition(std::string_view docText, int nsxLine1,
                             int nsxCol1) {
  int line0 = std::max(0, nsxLine1 - 1);
  int targetCol1 = std::max(1, nsxCol1);
  LineByteSlice slice = findZeroBasedLine(docText, line0);
  if (!slice.found) {
    if (docText.empty())
      return LspPosition{line0, targetCol1 - 1};
    return byteOffsetToLspPosition(docText, docText.size());
  }

  size_t idx = slice.begin;
  int utf16Char = 0;
  if (slice.hasLeadingBom && idx + 3 <= slice.end) {
    idx += 3;
    utf16Char += 1;
  }

  int curNsxCol = 1;
  while (idx < slice.end && curNsxCol < targetCol1) {
    size_t step = 1;
    int units = 1;
    decodeUtf8Step(docText, idx, step, units);
    idx = std::min(slice.end, idx + step);
    utf16Char += units;
    ++curNsxCol;
  }
  return LspPosition{line0, utf16Char};
}

void lspToNsxPosition(std::string_view docText, const LspPosition &lspPos,
                      int &nsxLine1Out, int &nsxCol1Out) {
  int line0 = std::max(0, lspPos.line);
  int targetChar0 = std::max(0, lspPos.character);
  nsxLine1Out = line0 + 1;

  LineByteSlice slice = findZeroBasedLine(docText, line0);
  if (!slice.found) {
    nsxCol1Out = targetChar0 + 1;
    return;
  }

  size_t idx = slice.begin;
  int curUtf16 = 0;
  if (slice.hasLeadingBom && idx + 3 <= slice.end) {
    if (targetChar0 == 0) {
      nsxCol1Out = 1;
      return;
    }
    idx += 3;
    curUtf16 += 1;
  }

  int nsxCol = 1;
  while (idx < slice.end && curUtf16 < targetChar0) {
    size_t step = 1;
    int units = 1;
    decodeUtf8Step(docText, idx, step, units);
    if (curUtf16 + units > targetChar0)
      break;
    idx = std::min(slice.end, idx + step);
    curUtf16 += units;
    ++nsxCol;
  }
  nsxCol1Out = nsxCol;
}

LspRange nsxSpanToLspRange(std::string_view docText, int startLine1,
                           int startCol1, int endLine1, int endCol1) {
  int normEndLine = (endLine1 >= startLine1) ? endLine1 : startLine1;
  int normEndCol =
      (normEndLine > startLine1 || endCol1 >= startCol1) ? endCol1 : startCol1;
  LspPosition startPos = nsxToLspPosition(docText, startLine1, startCol1);
  LspPosition endPos = nsxToLspPosition(docText, normEndLine, normEndCol);
  if (endPos < startPos)
    endPos = startPos;
  return LspRange{startPos, endPos};
}

size_t lspPositionToByteOffset(std::string_view docText,
                               const LspPosition &pos) {
  int line0 = std::max(0, pos.line);
  int targetChar0 = std::max(0, pos.character);
  LineByteSlice slice = findZeroBasedLine(docText, line0);
  if (!slice.found)
    return docText.size();

  size_t idx = slice.begin;
  int curUtf16 = 0;
  while (idx < slice.end && curUtf16 < targetChar0) {
    size_t step = 1;
    int units = 1;
    decodeUtf8Step(docText, idx, step, units);
    if (curUtf16 + units > targetChar0)
      break;
    idx = std::min(slice.end, idx + step);
    curUtf16 += units;
  }
  return idx;
}

LspPosition byteOffsetToLspPosition(std::string_view docText,
                                    size_t byteOffset) {
  size_t limit = std::min(byteOffset, docText.size());
  int line0 = 0;
  int char0 = 0;
  size_t idx = 0;

  while (idx < limit) {
    char c = docText[idx];
    if (c == '\r') {
      ++idx;
      if (idx < docText.size() && docText[idx] == '\n') {
        if (idx < limit)
          ++idx;
      }
      ++line0;
      char0 = 0;
      continue;
    }
    if (c == '\n') {
      ++idx;
      ++line0;
      char0 = 0;
      continue;
    }
    size_t step = 1;
    int units = 1;
    decodeUtf8Step(docText, idx, step, units);
    if (idx + step > limit)
      break;
    idx += step;
    char0 += units;
  }
  return LspPosition{line0, char0};
}

std::string extractLinePrefixToLspChar(std::string_view docText,
                                       const LspPosition &pos) {
  LineByteSlice slice = findZeroBasedLine(docText, std::max(0, pos.line));
  if (!slice.found)
    return {};
  size_t endOff = lspPositionToByteOffset(docText, pos);
  endOff = std::clamp(endOff, slice.begin, slice.end);
  return std::string(docText.substr(slice.begin, endOff - slice.begin));
}

} // namespace nsx::lsp
