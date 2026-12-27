// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_LSPSERVER_H
#define NSX_LSP_LSPSERVER_H

#include "nsx/LSP/Json.h"
#include "nsx/LSP/LspWorkspace.h"

#include <istream> // IWYU pragma: keep
#include <ostream> // IWYU pragma: keep
#include <string_view>
#include <vector>

namespace nsx::lsp {

class LspServer {
public:
  LspServer(std::istream &in, std::ostream &out, std::ostream *errLog = nullptr)
      : in_(in), out_(out), errLog_(errLog) {}

  int run();

private:
  std::istream &in_;
  std::ostream &out_;
  std::ostream *errLog_ = nullptr;
  LspWorkspace workspace_;
  bool initialized_ = false;
  bool shutdownRequested_ = false;
  bool shouldExit_ = false;
  int exitCode_ = 0;

  void logMessage(std::string_view msg) const;
  void emitNotifications(const std::vector<JsonValue> &notifications);
  void handleMessage(const JsonValue &msg);
  void handleRequest(const JsonValue &id, std::string_view method,
                     const JsonValue &params);
  bool dispatchFeatureRequest(const JsonValue &id, std::string_view method,
                              const JsonValue &params);
  void handleNotification(std::string_view method, const JsonValue &params);
  void handleDidOpenNotification(const JsonValue &params);
  void handleDidChangeNotification(const JsonValue &params);
  JsonValue handleInitialize(const JsonValue &params);
};

} // namespace nsx::lsp

#endif // NSX_LSP_LSPSERVER_H
