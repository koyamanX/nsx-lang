# `@nsx/wasm`

Single-bundle Emscripten WebAssembly engine and zero-dependency TypeScript WebWorker SDK for **NSX Web Studio 1.0** and Node.js tools.

## Included Capabilities (Zero LLVM/MLIR/CIRCT Runtime Dependency)

- **Error-Recovery Frontend & `SemanticIndex` (`analyze`, `check`, `compile`)**: Full preprocessing (`#include`, `#define`), error-recovery parsing with Fix-it hints, width inference, and `SemanticIndex` symbols, hover markdown, and go-to-definition queries across virtual workspaces.
- **Formatter & Static Linter (`format`, `lint`)**: Comment-preserving NSX formatter and static quality checks (`W5001`–`W5005`) with rule/file filtering.
- **Bitwuzla Formal Verification (`verify`)**: Bounded model checking (BMC) and k-induction (`prove: true`) for implicit write/driver/FSM/memory safety properties, producing VCD and `@nsx/ui`-compatible counterexample waveform JSON.
- **4-State Cycle Simulator (`simulate`)**: Native 4-state (`0/1/X/Z`) simulation with `_display`/`_monitor` stdout capture, stimulus scripting, and `@nsx/ui`-compatible waveform JSON.
- **Diagram Generation (`diagram`)**: Hardware block (`block`), FSM (`fsm`), and control-flow (`flow`) diagrams in `@nsx/ui`-compatible ELK JSON, SVG, and Mermaid formats.
- **1:1 SystemVerilog Preview (`emitDebugSv`)**: CIRCT-free `-O0` readable behavioral SystemVerilog-2012 preview and `schema_version: "1.0"` `.debug.json` symbol map.
- **Non-Blocking Worker Client (`NsxWasmWorkerClient`)**: Isomorphic Browser WebWorker / Node.js `worker_threads` client with instant mid-flight cancellation (`AbortSignal`, `cancel(requestId)`, `cancelAll()`) and transparent worker respawn.

## Usage

### Non-Blocking WebWorker Client (Recommended for Browser UI)

```ts
import { NsxWasmWorkerClient } from '@nsx/wasm';

const client = new NsxWasmWorkerClient();
const controller = new AbortController();

const verifyRes = await client.verify(
  [{ path: 'top.nsx', content: sourceText }],
  { bound: 10, prove: true },
  { signal: controller.signal },
);
```

### Direct Engine (Inside Custom Workers or CLI Scripts)

```ts
import { NsxWasmEngine } from '@nsx/wasm';

const engine = await NsxWasmEngine.create();
const formatted = engine.format(sourceText);
const svPreview = engine.emitDebugSv({ filename: 'top.nsx', source: formatted });
```

## License

Apache-2.0. See `LICENSE.md` and `NOTICE.md`.
