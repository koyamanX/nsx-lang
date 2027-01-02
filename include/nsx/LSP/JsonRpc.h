// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_JSONRPC_H
#define NSX_LSP_JSONRPC_H

#include "nsx/LSP/Json.h"

#include <istream> // IWYU pragma: keep
#include <ostream> // IWYU pragma: keep
#include <string>
#include <string_view>

namespace nsx::lsp {

namespace rpc_err {
constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kInternalError = -32603;
constexpr int kServerNotInitialized = -32002;
} // namespace rpc_err

enum class ReadFrameStatus {
  Ok,
  Eof,
  ProtocolError,
};

ReadFrameStatus readLspFrame(std::istream &in, std::string &payloadOut,
                             std::string &errOut);

void writeLspFrame(std::ostream &out, const JsonValue &message);

JsonValue makeRpcResponse(JsonValue id, JsonValue result);
JsonValue makeRpcErrorResponse(JsonValue id, int code,
                               std::string_view message);
JsonValue makeRpcNotification(std::string_view method, JsonValue params);

} // namespace nsx::lsp

#endif // NSX_LSP_JSONRPC_H
