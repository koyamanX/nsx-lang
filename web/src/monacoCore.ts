// SPDX-License-Identifier: Apache-2.0
import 'monaco-editor/esm/vs/editor/edcore.main.js';
import * as monaco from 'monaco-editor/esm/vs/editor/editor.api.js';

interface MonacoGlobalScope {
  MonacoEnvironment?: {
    getWorker: (_workerId: string, _label: string) => Worker;
  };
}

export function configureMonacoWorkers(): void {
  const scope = globalThis as unknown as MonacoGlobalScope;
  if (scope.MonacoEnvironment) {
    return;
  }
  scope.MonacoEnvironment = {
    getWorker: () =>
      new Worker(new URL('./editor.worker.js', import.meta.url), {
        type: 'module',
      }),
  };
}

export { monaco };
