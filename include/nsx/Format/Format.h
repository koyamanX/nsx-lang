// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FORMAT_FORMAT_H
#define NSX_FORMAT_FORMAT_H

#include <cstddef>
#include <string>

namespace nsx::format {

/// Line-aligned text edit computed for 1-based inclusive [startLine, endLine].
/// Suitable for LSP `textDocument/rangeFormatting` and Web IDE range edits.
/// When `hasChange` is true, replacing `rawInput[startOffset .. endOffset)`
/// with `replacement` formats lines `[startLine, endLine]` while preserving
/// every byte outside that line span verbatim.
struct FormatTextEdit {
  int startLine = 0;
  int endLine = 0;
  std::size_t startOffset = 0;
  std::size_t endOffset = 0;
  std::string replacement;
  bool hasChange = false;
};

/// Formats NSX/NSL source code while preserving comments, literals, and order.
std::string formatNsxSource(const std::string &rawInput);

/// Computes the formatting edit for 1-based inclusive [startLine, endLine]
/// using full-file syntactic and block-nesting context.
FormatTextEdit computeNsxRangeEdit(const std::string &rawInput, int startLine,
                                   int endLine);

/// Formats only the 1-based inclusive line range [startLine, endLine] using
/// full-file syntactic and block-nesting context, leaving all lines outside
/// the range 100% byte-for-byte untouched.
std::string formatNsxRange(const std::string &rawInput, int startLine,
                           int endLine);

} // namespace nsx::format

#endif // NSX_FORMAT_FORMAT_H
