// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/Uri.h"

#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace nsx::lsp {

namespace {

int hexValue(char ch) {
  auto uc = static_cast<unsigned char>(ch);
  if (uc >= '0' && uc <= '9')
    return static_cast<int>(uc - '0');
  if (uc >= 'a' && uc <= 'f')
    return static_cast<int>(uc - 'a') + 10;
  if (uc >= 'A' && uc <= 'F')
    return static_cast<int>(uc - 'A') + 10;
  return -1;
}

std::string percentDecode(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    if (input[i] == '%' && i + 2 < input.size()) {
      int hi = hexValue(input[i + 1]);
      int lo = hexValue(input[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(input[i]);
  }
  return out;
}

bool isUriUnreserved(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
         c == '~';
}

std::string percentEncodePath(std::string_view slashPath) {
  static constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string out;
  out.reserve(slashPath.size() + 16);
  for (size_t i = 0; i < slashPath.size(); ++i) {
    auto ch = static_cast<unsigned char>(slashPath[i]);
    const bool isWinDriveColon =
        (i == 2 && ch == ':' && slashPath[0] == '/' &&
         std::isalpha(static_cast<unsigned char>(slashPath[1])));
    if (ch == '/' || isWinDriveColon || isUriUnreserved(ch)) {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('%');
      out.push_back(kHex[(ch >> 4U) & 0x0FU]);
      out.push_back(kHex[ch & 0x0FU]);
    }
  }
  return out;
}

bool equalsIgnoreCaseAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    auto ca = static_cast<unsigned char>(a[i]);
    auto cb = static_cast<unsigned char>(b[i]);
    if (std::tolower(ca) != std::tolower(cb))
      return false;
  }
  return true;
}

bool isWindowsDrivePrefix(std::string_view s) {
  return s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) != 0 &&
         s[1] == ':';
}

} // namespace

std::string normalizeFilePath(const std::string &rawPath) {
  if (rawPath.empty())
    return {};
  std::filesystem::path p(rawPath);
  std::error_code ec;
  if (p.is_relative()) {
    std::filesystem::path absP = std::filesystem::absolute(p, ec);
    if (!ec && !absP.empty())
      p = std::move(absP);
  }
  std::filesystem::path weakP = std::filesystem::weakly_canonical(p, ec);
  std::string out =
      (!ec && !weakP.empty()) ? weakP.string() : p.lexically_normal().string();
  if (isWindowsDrivePrefix(out)) {
    out[0] =
        static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
  }
  return out;
}

std::string canonicalPathKey(const std::string &rawPath) {
  std::string norm = normalizeFilePath(rawPath);
#ifdef _WIN32
  for (char &ch : norm) {
    if (ch == '\\')
      ch = '/';
    else
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
#endif
  return norm;
}

std::string uriToFilePath(std::string_view uri) {
  if (uri.empty())
    return {};
  static constexpr std::string_view kFileScheme = "file://";
  if (uri.size() < kFileScheme.size() ||
      !equalsIgnoreCaseAscii(uri.substr(0, kFileScheme.size()), kFileScheme)) {
    if (uri.find("://") != std::string_view::npos)
      return {};
    return normalizeFilePath(std::string(uri));
  }

  std::string_view rest = uri.substr(kFileScheme.size());
  size_t slashPos = rest.find('/');
  std::string authority = percentDecode(
      slashPos == std::string_view::npos ? rest : rest.substr(0, slashPos));
  std::string decodedPath =
      slashPos == std::string_view::npos ? "" : percentDecode(rest.substr(slashPos));

  // Trim URI query/fragment if present.
  if (size_t qPos = rest.find_first_of("?#"); qPos != std::string_view::npos) {
    std::string_view cleanRest = rest.substr(0, qPos);
    size_t cleanSlash = cleanRest.find('/');
    authority = percentDecode(cleanSlash == std::string_view::npos
                                  ? cleanRest
                                  : cleanRest.substr(0, cleanSlash));
    decodedPath = cleanSlash == std::string_view::npos
                      ? ""
                      : percentDecode(cleanRest.substr(cleanSlash));
  }

  std::string combined;
  if (!authority.empty() && !equalsIgnoreCaseAscii(authority, "localhost")) {
    if (isWindowsDrivePrefix(authority) && authority.size() == 2) {
      combined = authority + decodedPath;
    } else {
      combined = "//" + authority + decodedPath;
    }
  } else if (decodedPath.size() >= 3 && decodedPath[0] == '/' &&
             isWindowsDrivePrefix(std::string_view(decodedPath).substr(1))) {
    combined = decodedPath.substr(1);
  } else {
    combined = std::move(decodedPath);
  }
  return normalizeFilePath(combined);
}

std::string filePathToUri(const std::string &filePath) {
  std::string norm = normalizeFilePath(filePath);
  if (norm.empty())
    return {};
  for (char &ch : norm) {
    if (ch == '\\')
      ch = '/';
  }
  if (isWindowsDrivePrefix(norm)) {
    norm.insert(norm.begin(), '/');
    return "file://" + percentEncodePath(norm);
  }
  if (norm.rfind("//", 0) == 0)
    return "file:" + percentEncodePath(norm);
  if (norm.front() != '/')
    norm.insert(norm.begin(), '/');
  return "file://" + percentEncodePath(norm);
}

} // namespace nsx::lsp
