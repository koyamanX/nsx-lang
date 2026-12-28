<!-- SPDX-License-Identifier: Apache-2.0 -->
# NSX Web Studio 1.0 (`@nsx/web-studio`)

**NSX Web Studio** is a 100% serverless, offline-capable browser IDE for the NSX hardware description language. Every compiler stage—preprocessing, parsing, semantic analysis, `W5xxx` lint diagnostics with QuickFix (`fixits`), formatting, ELK block/FSM/flow diagram synthesis, `-O0` 1:1 SystemVerilog preview, 4-state cycle simulation, and Bitwuzla SMT bounded model checking & `k`-induction—executes locally inside a browser WebWorker via `@nsx/wasm`.

## Features

- **Monaco Editor Language Intelligence**:
  - Full Monarch syntax highlighting for NSX (`specs/reserved-words.csv`), `nsx.toml`, and `-O0` SystemVerilog.
  - Debounced background `@nsx/wasm` WebWorker analysis with mid-flight `AbortController` cancellation.
  - Live error & `W5xxx` lint markers, QuickFix (`CodeActionProvider`), Hover (`HoverProvider` showing bit-width, signedness, `func_in`/`func_out` terminals, and `NSX-*` requirement IDs), cross-file Go-to-Definition, Completion, and Document Formatting (`Shift+Alt+F`).
- **3-Way Cross-Probing (`@nsx/ui`)**:
  - Interactive `Block`, `FSM`, and `Flow` SVG diagrams synchronized with the native 4-state / enum / collapsible-struct waveform viewer and Monaco source editor.
- **1-Click URL Fragment Sharing (`#project=` & `#sample=`)**:
  - `#project=<payload>`: unpadded RFC 4648 Base64URL over raw DEFLATE (`deflate-raw`) UTF-8 JSON (`SharedStudioProject` v1) with optional `autorun` (`verify` | `sim` | `diagram` | `analyze`).
  - `#sample=<sampleId>&autorun=verify|sim|diagram`: opens any built-in Sample Gallery workspace directly.
- **Zero External Network Calls**:
  - Static relative (`./`) assets in `web/dist/` run offline from any static HTTP host or subpath (e.g. `/` or `/nsx-lang/studio/`).

## Building & Testing

```bash
# 1. Build Emscripten Wasm module, @nsx/ui, and @nsx/wasm from repository root
emcmake cmake -S . -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release -DNSX_STANDALONE_FRONTEND_ONLY=ON -DCMAKE_CXX_FLAGS="-Werror"
cmake --build build-wasm
npm --prefix packages/ui ci && npm --prefix packages/ui run build
npm --prefix wasm ci && npm --prefix wasm run build

# 2. Install, typecheck, test, and build NSX Web Studio
npm --prefix web ci
npm --prefix web run typecheck
npm --prefix web run test:unit
npm --prefix web run build
# Install Chromium before running Playwright E2E tests (on Linux, --with-deps may require elevated privileges)
(cd web && npx playwright install --with-deps chromium)
npm --prefix web run test:e2e
```

## License

Licensed under the Apache License, Version 2.0 (`Apache-2.0`). See repository root `LICENSE.md`, `NOTICE.md`, and `packaging/THIRD_PARTY_NOTICES.md`.
