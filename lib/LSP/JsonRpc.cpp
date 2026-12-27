// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/JsonRpc.h"

#include "nsx/LSP/Json.h"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <ios> // IWYU pragma: keep
#include <istream>
#include <ostream> // IWYU pragma: keep
#include <string>
#include <string_view>
#include <utility>

namespace nsx::lsp {

namespace {

constexpr int64_t kMaxFrameBytes = 128LL * 1024LL * 1024LL;

bool startsWithAsciiCaseInsensitive(std::string_view text,
                                    std::string_view lowerPrefix) {
  if (text.size() < lowerPrefix.size())
    return false;
  for (size_t i = 0; i < lowerPrefix.size(); ++i) {
    auto ch = static_cast<unsigned char>(text[i]);
    if (static_cast<char>(std::tolower(ch)) != lowerPrefix[i])
      return false;
  }
  return true;
}

bool parseContentLengthValue(std::string_view raw, int64_t &outLen) {
  size_t b = 0;
  while (b < raw.size() && (raw[b] == ' ' || raw[b] == '\t'))
    ++b;
  size_t e = raw.size();
  while (e > b && (raw[e - 1] == ' ' || raw[e - 1] == '\t'))
    --e;
  if (b >= e)
    return false;

  int64_t acc = 0;
  for (size_t i = b; i < e; ++i) {
    if (raw[i] < '0' || raw[i] > '9')
      return false;
    acc = (acc * 10) + static_cast<int64_t>(raw[i] - '0');
    if (acc > kMaxFrameBytes)
      return false;
  }
  outLen = acc;
  return true;
}

} // namespace

ReadFrameStatus readLspFrame(std::istream &in, std::string &payloadOut,
                             std::string &errOut) {
  payloadOut.clear();
  errOut.clear();

  int64_t contentLength = -1;
  bool sawHeaderLine = false;
  std::string line;

  while (true) {
    if (!std::getline(in, line)) {
      if (!sawHeaderLine && line.empty())
        return ReadFrameStatus::Eof;
      errOut = "unexpected EOF while reading LSP headers";
      return ReadFrameStatus::ProtocolError;
    }
    sawHeaderLine = true;
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty())
      break;

    static constexpr std::string_view kClHeader = "content-length:";
    if (startsWithAsciiCaseInsensitive(line, kClHeader)) {
      std::string_view valPart =
          std::string_view(line).substr(kClHeader.size());
      if (!parseContentLengthValue(valPart, contentLength)) {
        errOut = "invalid Content-Length header value";
        return ReadFrameStatus::ProtocolError;
      }
    }
  }

  if (contentLength < 0) {
    errOut = "missing Content-Length header in LSP frame";
    return ReadFrameStatus::ProtocolError;
  }

  payloadOut.resize(static_cast<size_t>(contentLength));
  if (contentLength > 0) {
    in.read(payloadOut.data(), static_cast<std::streamsize>(contentLength));
    if (in.gcount() != static_cast<std::streamsize>(contentLength)) {
      errOut = "unexpected EOF while reading LSP frame payload";
      return ReadFrameStatus::ProtocolError;
    }
  }
  return ReadFrameStatus::Ok;
}

void writeLspFrame(std::ostream &out, const JsonValue &message) {
  std::string payload = serializeJson(message);
  out << "Content-Length: " << payload.size() << "\r\n\r\n" << payload;
  out.flush();
}

JsonValue makeRpcResponse(JsonValue id, JsonValue result) {
  return JsonValue::object({
      {"jsonrpc", "2.0"},
      {"id", std::move(id)},
      {"result", std::move(result)},
  });
}

JsonValue makeRpcErrorResponse(JsonValue id, int code,
                               std::string_view message) {
  return JsonValue::object({
      {"jsonrpc", "2.0"},
      {"id", std::move(id)},
      {"error",
       JsonValue::object({
           {"code", code},
           {"message", std::string(message)},
       })},
  });
}

JsonValue makeRpcNotification(std::string_view method, JsonValue params) {
  return JsonValue::object({
      {"jsonrpc", "2.0"},
      {"method", std::string(method)},
      {"params", std::move(params)},
  });
}

} // namespace nsx::lsp
