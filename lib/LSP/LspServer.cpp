// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/LspServer.h"

#include "nsx/LSP/Json.h"
#include "nsx/LSP/JsonRpc.h"
#include "nsx/LSP/LspFeatures.h"
#include "nsx/LSP/Uri.h"
#include "nsx/Version.h"

#include <istream> // IWYU pragma: keep
#include <ostream> // IWYU pragma: keep
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::lsp {

namespace {

JsonValue buildServerCapabilities() {
  return JsonValue::object({
      {"positionEncoding", "utf-16"},
      {"textDocumentSync",
       JsonValue::object({
           {"openClose", true},
           {"change", 2},
           {"save", JsonValue::object({{"includeText", true}})},
       })},
      {"hoverProvider", true},
      {"definitionProvider", true},
      {"referencesProvider", true},
      {"renameProvider", JsonValue::object({{"prepareProvider", true}})},
      {"documentSymbolProvider", true},
      {"completionProvider",
       JsonValue::object({
           {"triggerCharacters", JsonValue::array({".", "_"})},
       })},
      {"codeActionProvider",
       JsonValue::object({
           {"codeActionKinds", JsonValue::array({"quickfix"})},
       })},
      {"documentFormattingProvider", true},
      {"documentRangeFormattingProvider", true},
  });
}

} // namespace

void LspServer::logMessage(std::string_view msg) const {
  if (!errLog_)
    return;
  *errLog_ << "[nsxd] " << msg << '\n';
  errLog_->flush();
}

void LspServer::emitNotifications(const std::vector<JsonValue> &notifications) {
  for (const auto &notif : notifications)
    writeLspFrame(out_, notif);
}

int LspServer::run() {
  std::string payload;
  std::string err;

  while (!shouldExit_) {
    ReadFrameStatus st = readLspFrame(in_, payload, err);
    if (st == ReadFrameStatus::Eof)
      break;
    if (st == ReadFrameStatus::ProtocolError) {
      logMessage("protocol frame error: " + err);
      writeLspFrame(out_,
                    makeRpcErrorResponse(nullptr, rpc_err::kParseError, err));
      if (in_.eof() || in_.bad())
        break;
      continue;
    }

    JsonValue msg;
    std::string parseErr;
    if (!parseJson(payload, msg, parseErr)) {
      logMessage("JSON parse error: " + parseErr);
      writeLspFrame(
          out_, makeRpcErrorResponse(nullptr, rpc_err::kParseError, parseErr));
      continue;
    }
    handleMessage(msg);
  }
  return exitCode_;
}

void LspServer::handleMessage(const JsonValue &msg) {
  if (!msg.isObject()) {
    writeLspFrame(out_, makeRpcErrorResponse(nullptr, rpc_err::kInvalidRequest,
                                             "expected JSON-RPC object"));
    return;
  }

  const JsonValue *idPtr = msg.find("id");
  const JsonValue *methodPtr = msg.find("method");
  if (!methodPtr || !methodPtr->isString()) {
    if (idPtr) {
      writeLspFrame(out_, makeRpcErrorResponse(*idPtr, rpc_err::kInvalidRequest,
                                               "missing string 'method'"));
    }
    return;
  }

  std::string_view method = methodPtr->asString();
  JsonValue emptyParams = JsonValue::object();
  const JsonValue *paramsPtr = msg.find("params");
  const JsonValue &params = (paramsPtr != nullptr) ? *paramsPtr : emptyParams;

  if (idPtr != nullptr)
    handleRequest(*idPtr, method, params);
  else
    handleNotification(method, params);
}

JsonValue LspServer::handleInitialize(const JsonValue &params) {
  if (params.isObject()) {
    if (const JsonValue *folders = params.find("workspaceFolders");
        folders && folders->isArray()) {
      for (const auto &f : folders->asArray()) {
        if (const JsonValue *u = f.find("uri"); u && u->isString())
          workspace_.addWorkspaceRoot(uriToFilePath(u->asString()));
      }
    }
    if (const JsonValue *rootUri = params.find("rootUri");
        rootUri && rootUri->isString()) {
      workspace_.addWorkspaceRoot(uriToFilePath(rootUri->asString()));
    } else if (const JsonValue *rootPath = params.find("rootPath");
               rootPath && rootPath->isString()) {
      workspace_.addWorkspaceRoot(rootPath->strVal());
    }
  }
  initialized_ = true;
  return JsonValue::object({
      {"capabilities", buildServerCapabilities()},
      {"serverInfo",
       JsonValue::object({
           {"name", "nsxd"},
           {"version", nsx::getNsxVersionString()},
       })},
  });
}

bool LspServer::dispatchFeatureRequest(const JsonValue &id,
                                       std::string_view method,
                                       const JsonValue &params) {
  if (method == "textDocument/hover") {
    writeLspFrame(out_, makeRpcResponse(id, handleHover(workspace_, params)));
    return true;
  }
  if (method == "textDocument/definition") {
    writeLspFrame(out_,
                  makeRpcResponse(id, handleDefinition(workspace_, params)));
    return true;
  }
  if (method == "textDocument/references") {
    writeLspFrame(out_,
                  makeRpcResponse(id, handleReferences(workspace_, params)));
    return true;
  }
  if (method == "textDocument/prepareRename") {
    writeLspFrame(out_,
                  makeRpcResponse(id, handlePrepareRename(workspace_, params)));
    return true;
  }
  if (method == "textDocument/rename") {
    int errCode = 0;
    std::string errMsg;
    JsonValue res = handleRename(workspace_, params, errCode, errMsg);
    if (errCode != 0)
      writeLspFrame(out_, makeRpcErrorResponse(id, errCode, errMsg));
    else
      writeLspFrame(out_, makeRpcResponse(id, std::move(res)));
    return true;
  }
  if (method == "textDocument/documentSymbol") {
    writeLspFrame(
        out_, makeRpcResponse(id, handleDocumentSymbol(workspace_, params)));
    return true;
  }
  if (method == "textDocument/completion") {
    writeLspFrame(out_,
                  makeRpcResponse(id, handleCompletion(workspace_, params)));
    return true;
  }
  if (method == "textDocument/codeAction") {
    writeLspFrame(out_,
                  makeRpcResponse(id, handleCodeAction(workspace_, params)));
    return true;
  }
  if (method == "textDocument/formatting") {
    writeLspFrame(out_,
                  makeRpcResponse(id, handleFormatting(workspace_, params)));
    return true;
  }
  if (method == "textDocument/rangeFormatting") {
    writeLspFrame(
        out_, makeRpcResponse(id, handleRangeFormatting(workspace_, params)));
    return true;
  }
  return false;
}

void LspServer::handleRequest(const JsonValue &id, std::string_view method,
                              const JsonValue &params) {
  if (shutdownRequested_) {
    writeLspFrame(out_,
                  makeRpcErrorResponse(id, rpc_err::kInvalidRequest,
                                       "server has already shut down"));
    return;
  }
  if (!initialized_) {
    if (method == "initialize") {
      writeLspFrame(out_, makeRpcResponse(id, handleInitialize(params)));
      return;
    }
    writeLspFrame(out_,
                  makeRpcErrorResponse(id, rpc_err::kServerNotInitialized,
                                       "server not initialized"));
    return;
  }
  if (method == "initialize") {
    writeLspFrame(out_, makeRpcErrorResponse(id, rpc_err::kInvalidRequest,
                                             "server already initialized"));
    return;
  }
  if (method == "shutdown") {
    shutdownRequested_ = true;
    writeLspFrame(out_, makeRpcResponse(id, nullptr));
    return;
  }
  if (dispatchFeatureRequest(id, method, params))
    return;

  writeLspFrame(
      out_, makeRpcErrorResponse(id, rpc_err::kMethodNotFound,
                                 "method not found: " + std::string(method)));
}

void LspServer::handleDidOpenNotification(const JsonValue &params) {
  const JsonValue *td = params.find("textDocument");
  if (!td || !td->isObject())
    return;
  const JsonValue *uri = td->find("uri");
  const JsonValue *text = td->find("text");
  if (!uri || !uri->isString() || !text || !text->isString())
    return;
  const JsonValue *ver = td->find("version");
  int version = ver ? static_cast<int>(ver->asInt()) : 0;
  emitNotifications(workspace_.didOpen(uri->asString(), version, text->strVal()));
}

void LspServer::handleDidChangeNotification(const JsonValue &params) {
  const JsonValue *td = params.find("textDocument");
  const JsonValue *changes = params.find("contentChanges");
  if (!td || !td->isObject() || !changes)
    return;
  const JsonValue *uri = td->find("uri");
  if (!uri || !uri->isString())
    return;
  const JsonValue *ver = td->find("version");
  int version = ver ? static_cast<int>(ver->asInt()) : 0;
  emitNotifications(workspace_.didChange(uri->asString(), version, *changes));
}

void LspServer::handleNotification(std::string_view method,
                                   const JsonValue &params) {
  if (method == "exit") {
    shouldExit_ = true;
    exitCode_ = shutdownRequested_ ? 0 : 1;
    return;
  }
  if (!initialized_ || shutdownRequested_)
    return;
  if (method == "initialized" || method == "$/cancelRequest" ||
      method == "$/setTrace") {
    return;
  }
  if (method == "textDocument/didOpen") {
    handleDidOpenNotification(params);
    return;
  }
  if (method == "textDocument/didChange") {
    handleDidChangeNotification(params);
    return;
  }
  const JsonValue *td = params.find("textDocument");
  const JsonValue *uri = td ? td->find("uri") : nullptr;
  if (!uri || !uri->isString())
    return;
  if (method == "textDocument/didSave")
    emitNotifications(workspace_.didSave(uri->asString(), params.find("text")));
  else if (method == "textDocument/didClose")
    emitNotifications(workspace_.didClose(uri->asString()));
}

} // namespace nsx::lsp
