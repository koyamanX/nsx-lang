// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Diagnostic.h"

#include <array>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace nsx::fe {

std::string jsonEscape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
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
    default:
      if (c < 0x20) {
        std::array<char, 8> buf{};
        std::snprintf(buf.data(), buf.size(), "\\u%04x", c);
        out += buf.data();
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  return out;
}

std::string diagnosticsToJson(const std::vector<Diagnostic> &diags) {
  std::ostringstream os;
  os << "[";
  for (size_t i = 0; i < diags.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &d = diags[i];
    os << "{"
       << "\"code\":\"" << jsonEscape(d.code) << "\","
       << "\"stage\":\"" << jsonEscape(d.stage) << "\","
       << "\"file\":\"" << jsonEscape(d.loc.file) << "\","
       << "\"line\":" << d.loc.line << ","
       << "\"column\":" << d.loc.column << ","
       << "\"reason\":\"" << jsonEscape(d.reason) << "\""
       << "}";
  }
  os << "]";
  return os.str();
}

} // namespace nsx::fe
