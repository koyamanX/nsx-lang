// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/LspServer.h"
#include "nsx/Version.h"

#include <iostream>
#include <string_view>

#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif

namespace {

void printUsage(std::ostream &os) {
  os << "Usage: nsxd [--stdio] [--log-stderr] [--version] [--help]\n"
     << "\n"
     << "NSX Language Server (LSP 3.17 over stdio JSON-RPC)\n"
     << "\n"
     << "Options:\n"
     << "  --stdio        Communicate over standard input/output (default)\n"
     << "  --log-stderr   Emit internal server diagnostics to stderr\n"
     << "  --version      Print version information and exit\n"
     << "  -h, --help     Print this help message and exit\n";
}

} // namespace

int main(int argc, char **argv) {
  bool logStderr = false;
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "--version") {
      std::cout << "nsxd " << nsx::getNsxVersionString() << "\n";
      return 0;
    }
    if (arg == "--help" || arg == "-h") {
      printUsage(std::cout);
      return 0;
    }
    if (arg == "--stdio") {
      continue;
    }
    if (arg == "--log-stderr") {
      logStderr = true;
      continue;
    }
    std::cerr << "nsxd: unknown option '" << arg << "'\n";
    printUsage(std::cerr);
    return 1;
  }

#ifdef _WIN32
  (void)_setmode(_fileno(stdin), _O_BINARY);
  (void)_setmode(_fileno(stdout), _O_BINARY);
#endif

  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);

  nsx::lsp::LspServer server(std::cin, std::cout,
                             logStderr ? &std::cerr : nullptr);
  return server.run();
}
