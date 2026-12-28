// SPDX-License-Identifier: Apache-2.0
#include "McpCmd.h"

#include "McpTools.h"
#include "McpWorkspace.h"
#include "nsx/Version.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif

namespace nsx::cli {

namespace {

constexpr int kJsonRpcParseError = -32700;
constexpr int kJsonRpcInvalidRequest = -32600;
constexpr int kJsonRpcMethodNotFound = -32601;
constexpr int kJsonRpcInvalidParams = -32602;
constexpr int64_t kMaxMcpFrameBytes = (128LL * 1024LL) * 1024LL;

enum class McpFramingMode {
  Newline,
  ContentLength,
};

enum class FrameReadResult {
  Ok,
  Eof,
  FrameError,
};

void printMcpHelp(std::ostream &os) {
  os << "Usage: nsx mcp [--help | -h]\n\n"
     << "Start the NSX Model Context Protocol (MCP) server over stdio "
     << "(JSON-RPC 2.0).\n\n"
     << "Tools exposed:\n"
     << "  nsx_spec_lookup  Zero-hallucination NSX/EBNF/CLI specification search\n"
     << "  nsx_check        Syntax and semantic checking with spec_id & Fix-its\n"
     << "  nsx_lint         Static quality analysis (W5001..W5005) with Fix-its\n"
     << "  nsx_verify       Bitwuzla SMT BMC and k-induction safety verification\n"
     << "  nsx_test         In-process 4-state simulation testbench & coverage runner\n"
     << "  nsx_diagram      Block, FSM, and procedural flow diagram generator\n"
     << "  nsx_ppa          Early area, FF/memory bits, and critical-path estimator\n";
}

std::string_view trimAsciiWhitespace(std::string_view text) {
  size_t b = 0;
  while (b < text.size() && (text[b] == ' ' || text[b] == '\t'))
    ++b;
  size_t e = text.size();
  while (e > b && (text[e - 1U] == ' ' || text[e - 1U] == '\t'))
    --e;
  return text.substr(b, e - b);
}

bool hasHeaderPrefixIgnoreCase(std::string_view line,
                               std::string_view lowerPrefix) {
  if (line.size() < lowerPrefix.size())
    return false;
  for (size_t i = 0; i < lowerPrefix.size(); ++i) {
    auto ch = static_cast<unsigned char>(line[i]);
    if (static_cast<char>(std::tolower(ch)) != lowerPrefix[i])
      return false;
  }
  return true;
}

bool parseDecimalLength(std::string_view raw, int64_t &lenOut) {
  std::string_view trimmed = trimAsciiWhitespace(raw);
  if (trimmed.empty())
    return false;
  int64_t acc = 0;
  for (char c : trimmed) {
    if (c < '0' || c > '9')
      return false;
    acc = (acc * 10) + static_cast<int64_t>(c - '0');
    if (acc > kMaxMcpFrameBytes)
      return false;
  }
  lenOut = acc;
  return true;
}

FrameReadResult readContentLengthFrame(std::istream &in,
                                       std::string_view firstHeader,
                                       std::string &payloadOut,
                                       std::string &errOut) {
  static constexpr std::string_view kClPrefix = "content-length:";
  int64_t contentLen = -1;
  if (hasHeaderPrefixIgnoreCase(firstHeader, kClPrefix)) {
    if (!parseDecimalLength(firstHeader.substr(kClPrefix.size()), contentLen)) {
      errOut = "invalid Content-Length header value";
      return FrameReadResult::FrameError;
    }
  }

  std::string hdrLine;
  while (std::getline(in, hdrLine)) {
    if (!hdrLine.empty() && hdrLine.back() == '\r')
      hdrLine.pop_back();
    if (hdrLine.empty())
      break;
    std::string_view trimmed = trimAsciiWhitespace(hdrLine);
    if (hasHeaderPrefixIgnoreCase(trimmed, kClPrefix)) {
      if (!parseDecimalLength(trimmed.substr(kClPrefix.size()), contentLen)) {
        errOut = "invalid Content-Length header value";
        return FrameReadResult::FrameError;
      }
    }
  }
  if (contentLen < 0) {
    errOut = "missing Content-Length header";
    return FrameReadResult::FrameError;
  }
  payloadOut.assign(static_cast<size_t>(contentLen), '\0');
  if (contentLen > 0) {
    in.read(payloadOut.data(), static_cast<std::streamsize>(contentLen));
    if (in.gcount() != static_cast<std::streamsize>(contentLen)) {
      errOut = "unexpected EOF while reading Content-Length body";
      return FrameReadResult::FrameError;
    }
  }
  return FrameReadResult::Ok;
}

FrameReadResult readNextMcpFrame(std::istream &in, std::string &payloadOut,
                                 McpFramingMode &modeOut, std::string &errOut) {
  payloadOut.clear();
  errOut.clear();
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    std::string_view trimmed = trimAsciiWhitespace(line);
    if (trimmed.empty())
      continue;
    if (hasHeaderPrefixIgnoreCase(trimmed, "content-length:") ||
        hasHeaderPrefixIgnoreCase(trimmed, "content-type:")) {
      modeOut = McpFramingMode::ContentLength;
      return readContentLengthFrame(in, trimmed, payloadOut, errOut);
    }
    modeOut = McpFramingMode::Newline;
    payloadOut = std::move(line);
    return FrameReadResult::Ok;
  }
  return FrameReadResult::Eof;
}

void writeMcpFrame(std::ostream &out, McpFramingMode mode,
                   const llvm::json::Value &msg) {
  std::string payload = serializeJsonCompact(msg);
  if (mode == McpFramingMode::ContentLength)
    out << "Content-Length: " << payload.size() << "\r\n\r\n" << payload;
  else
    out << payload << '\n';
  out.flush();
}

llvm::json::Value makeJsonRpcResult(llvm::json::Value id,
                                    llvm::json::Value result) {
  return llvm::json::Object{
      {"jsonrpc", "2.0"},
      {"id", std::move(id)},
      {"result", std::move(result)},
  };
}

llvm::json::Value makeJsonRpcError(llvm::json::Value id, int code,
                                   std::string_view message) {
  return llvm::json::Object{
      {"jsonrpc", "2.0"},
      {"id", std::move(id)},
      {"error",
       llvm::json::Object{
           {"code", code},
           {"message", std::string(message)},
       }},
  };
}

std::string negotiateMcpProtocolVersion(const llvm::json::Object *params) {
  if (params != nullptr) {
    if (auto requested = params->getString("protocolVersion")) {
      if (*requested == "2024-11-05" || *requested == "2025-03-26" ||
          *requested == "2025-06-18") {
        return std::string(*requested);
      }
    }
  }
  return "2024-11-05";
}

llvm::json::Value handleInitializeMethod(const llvm::json::Value &id,
                                         const llvm::json::Value *paramsVal) {
  const llvm::json::Object *paramsObj = nullptr;
  if (paramsVal != nullptr && paramsVal->kind() != llvm::json::Value::Null) {
    paramsObj = paramsVal->getAsObject();
    if (paramsObj == nullptr) {
      return makeJsonRpcError(id, kJsonRpcInvalidParams,
                              "'initialize' params must be an object");
    }
  }
  llvm::json::Object result{
      {"protocolVersion", negotiateMcpProtocolVersion(paramsObj)},
      {"capabilities",
       llvm::json::Object{
           {"tools", llvm::json::Object{{"listChanged", false}}},
       }},
      {"serverInfo",
       llvm::json::Object{
           {"name", "nsx-mcp"},
           {"version", nsx::getNsxVersionString()},
       }},
      {"instructions",
       "NSX hardware description language MCP server. Query rules via "
       "nsx_spec_lookup, then check, lint, formally verify, simulate, diagram, "
       "and estimate PPA via nsx_check, nsx_lint, nsx_verify, nsx_test, "
       "nsx_diagram, and nsx_ppa."},
  };
  return makeJsonRpcResult(id, std::move(result));
}

llvm::json::Value handleToolsCallMethod(const char *argv0,
                                        const llvm::json::Value &id,
                                        const llvm::json::Value *paramsVal) {
  const llvm::json::Object *params =
      paramsVal != nullptr ? paramsVal->getAsObject() : nullptr;
  if (params == nullptr) {
    return makeJsonRpcError(id, kJsonRpcInvalidParams,
                            "'tools/call' requires a params object");
  }
  auto nameOpt = params->getString("name");
  if (!nameOpt || nameOpt->empty()) {
    return makeJsonRpcError(
        id, kJsonRpcInvalidParams,
        "'tools/call' requires non-empty string parameter 'name'");
  }

  llvm::json::Object emptyArgs;
  const llvm::json::Object *toolArgs = &emptyArgs;
  if (const llvm::json::Value *argVal = params->get("arguments")) {
    if (argVal->kind() != llvm::json::Value::Null) {
      toolArgs = argVal->getAsObject();
      if (toolArgs == nullptr) {
        return makeJsonRpcError(id, kJsonRpcInvalidParams,
                                "'tools/call' field 'arguments' must be an object");
      }
    }
  }

  McpToolOutcome outcome = dispatchMcpToolCall(argv0, *nameOpt, *toolArgs);
  if (outcome.unknownTool || outcome.invalidParams) {
    return makeJsonRpcError(id, kJsonRpcInvalidParams, outcome.rpcErrorMessage);
  }

  std::string textBody =
      serializeJsonCompact(llvm::json::Value(llvm::json::Object(outcome.structuredContent)));
  llvm::json::Object mcpRes{
      {"content",
       llvm::json::Array{
           llvm::json::Object{
               {"type", "text"},
               {"text", std::move(textBody)},
           },
       }},
      {"structuredContent", std::move(outcome.structuredContent)},
      {"isError", outcome.isToolError},
  };
  return makeJsonRpcResult(id, std::move(mcpRes));
}

bool isValidRpcIdType(const llvm::json::Value &idVal) {
  auto k = idVal.kind();
  return k == llvm::json::Value::Null || k == llvm::json::Value::String ||
         k == llvm::json::Value::Number;
}

void dispatchMcpMessage(const char *argv0, const llvm::json::Value &parsed,
                        McpFramingMode mode, std::ostream &protocolOut) {
  const llvm::json::Object *obj = parsed.getAsObject();
  if (obj == nullptr) {
    writeMcpFrame(protocolOut, mode,
                  makeJsonRpcError(nullptr, kJsonRpcInvalidRequest,
                                   "expected JSON-RPC 2.0 request object"));
    return;
  }

  const llvm::json::Value *idPtr = obj->get("id");
  if (idPtr != nullptr && !isValidRpcIdType(*idPtr)) {
    writeMcpFrame(protocolOut, mode,
                  makeJsonRpcError(nullptr, kJsonRpcInvalidRequest,
                                   "JSON-RPC 'id' must be string, number, or null"));
    return;
  }

  auto rpcVer = obj->getString("jsonrpc");
  auto methodOpt = obj->getString("method");
  if (!rpcVer || *rpcVer != "2.0" || !methodOpt || methodOpt->empty()) {
    llvm::json::Value errId = (idPtr != nullptr) ? *idPtr : llvm::json::Value(nullptr);
    writeMcpFrame(protocolOut, mode,
                  makeJsonRpcError(std::move(errId), kJsonRpcInvalidRequest,
                                   "invalid JSON-RPC 2.0 envelope"));
    return;
  }

  // Notifications carry no 'id' and must not emit any response frame.
  if (idPtr == nullptr)
    return;

  std::string_view method = *methodOpt;
  const llvm::json::Value *paramsPtr = obj->get("params");
  if (method == "initialize") {
    writeMcpFrame(protocolOut, mode, handleInitializeMethod(*idPtr, paramsPtr));
    return;
  }
  if (method == "ping") {
    writeMcpFrame(protocolOut, mode,
                  makeJsonRpcResult(*idPtr, llvm::json::Object{}));
    return;
  }
  if (method == "tools/list") {
    writeMcpFrame(protocolOut, mode,
                  makeJsonRpcResult(
                      *idPtr, llvm::json::Object{
                                  {"tools", buildAllMcpToolDefinitions()}}));
    return;
  }
  if (method == "tools/call") {
    writeMcpFrame(protocolOut, mode,
                  handleToolsCallMethod(argv0, *idPtr, paramsPtr));
    return;
  }

  writeMcpFrame(protocolOut, mode,
                makeJsonRpcError(*idPtr, kJsonRpcMethodNotFound,
                                 "method not found: " + std::string(method)));
}

int runMcpStdioLoop(const char *argv0) {
#ifdef _WIN32
  (void)_setmode(_fileno(stdin), _O_BINARY);
  (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
  // Isolate std::cout to an inert buffer so only protocolOut writes to stdout.
  std::ostringstream strayStdoutSink;
  std::streambuf *realStdoutBuf = std::cout.rdbuf(strayStdoutSink.rdbuf());
  std::ostream protocolOut(realStdoutBuf);

  std::string payload;
  std::string frameErr;
  McpFramingMode mode = McpFramingMode::Newline;

  while (true) {
    FrameReadResult st = readNextMcpFrame(std::cin, payload, mode, frameErr);
    if (st == FrameReadResult::Eof)
      break;
    if (st == FrameReadResult::FrameError) {
      writeMcpFrame(protocolOut, mode,
                    makeJsonRpcError(nullptr, kJsonRpcParseError, frameErr));
      if (std::cin.eof() || std::cin.bad())
        break;
      continue;
    }

    auto parsed = llvm::json::parse(payload);
    if (!parsed) {
      std::string errMsg = llvm::toString(parsed.takeError());
      writeMcpFrame(protocolOut, mode,
                    makeJsonRpcError(nullptr, kJsonRpcParseError, errMsg));
      continue;
    }
    dispatchMcpMessage(argv0, *parsed, mode, protocolOut);
    strayStdoutSink.str("");
    strayStdoutSink.clear();
  }

  std::cout.rdbuf(realStdoutBuf);
  return 0;
}

} // namespace

// @req CLI-1.9-001
// @req CLI-1.9-004
// @req CLI-3.0-001
// @req CLI-3.0-002
// @req CLI-3.0-003
int cmdMcp(const char *argv0, const std::vector<std::string> &args) {
  for (const auto &arg : args) {
    if (arg == "--help" || arg == "-h") {
      printMcpHelp(std::cout);
      return 0;
    }
  }
  if (!args.empty()) {
    const std::string &bad = args.front();
    if (!bad.empty() && bad[0] == '-')
      std::cerr << "nsx mcp: unknown option '" << bad << "'\n";
    else
      std::cerr << "nsx mcp: unexpected argument '" << bad << "'\n";
    return 2;
  }
  return runMcpStdioLoop(argv0);
}

} // namespace nsx::cli
