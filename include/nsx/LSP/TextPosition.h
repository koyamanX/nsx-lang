// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_TEXTPOSITION_H
#define NSX_LSP_TEXTPOSITION_H

#include "nsx/LSP/Json.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace nsx::lsp {

struct LspPosition {
  int line = 0;
  int character = 0;

  bool operator==(const LspPosition &other) const {
    return line == other.line && character == other.character;
  }
  bool operator!=(const LspPosition &other) const { return !(*this == other); }
  bool operator<(const LspPosition &other) const {
    return line != other.line ? (line < other.line)
                              : (character < other.character);
  }
  bool operator<=(const LspPosition &other) const { return !(other < *this); }
};

struct LspRange {
  LspPosition start;
  LspPosition end;
};

bool lspRangesOverlap(const LspRange &a, const LspRange &b);
LspRange mergeLspRanges(const LspRange &a, const LspRange &b);

JsonValue lspPositionToJson(const LspPosition &pos);
JsonValue lspRangeToJson(const LspRange &range);
JsonValue lspLocationToJson(std::string_view uri, const LspRange &range);
JsonValue lspTextEditToJson(const LspRange &range, std::string_view newText);

bool parseLspPosition(const JsonValue &obj, LspPosition &out);
bool parseLspRange(const JsonValue &obj, LspRange &out);

/// Converts 1-based NSX (line, codepoint-column) to 0-based UTF-16 LSP Position.
LspPosition nsxToLspPosition(std::string_view docText, int nsxLine1,
                             int nsxCol1);

/// Converts 0-based UTF-16 LSP Position to 1-based NSX (line, codepoint-column).
void lspToNsxPosition(std::string_view docText, const LspPosition &lspPos,
                      int &nsxLine1Out, int &nsxCol1Out);

/// Converts 1-based half-open NSX span [startLine:startCol, endLine:endCol)
/// to 0-based UTF-16 LSP Range.
LspRange nsxSpanToLspRange(std::string_view docText, int startLine1,
                           int startCol1, int endLine1, int endCol1);

/// Converts 0-based UTF-16 LSP Position to byte offset in `docText`.
size_t lspPositionToByteOffset(std::string_view docText,
                               const LspPosition &pos);

/// Converts byte offset in `docText` to 0-based UTF-16 LSP Position.
LspPosition byteOffsetToLspPosition(std::string_view docText,
                                    size_t byteOffset);

/// Extracts UTF-8 text on `pos.line` from column 0 up to `pos.character`.
std::string extractLinePrefixToLspChar(std::string_view docText,
                                       const LspPosition &pos);

} // namespace nsx::lsp

#endif // NSX_LSP_TEXTPOSITION_H
