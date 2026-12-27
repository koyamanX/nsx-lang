// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_URI_H
#define NSX_LSP_URI_H

#include <string>
#include <string_view>

namespace nsx::lsp {

/// Normalizes a filesystem path into a deterministic absolute/canonical form.
std::string normalizeFilePath(const std::string &rawPath);

/// Produces an OS-aware lookup key (case-folded with '/' on Windows).
std::string canonicalPathKey(const std::string &rawPath);

/// Converts a `file://` URI (with percent-encoding and POSIX/Windows paths)
/// into a normalized local filesystem path. Returns empty string on invalid URI.
std::string uriToFilePath(std::string_view uri);

/// Converts a local filesystem path into a standard RFC 8089 `file://` URI.
std::string filePathToUri(const std::string &filePath);

} // namespace nsx::lsp

#endif // NSX_LSP_URI_H
