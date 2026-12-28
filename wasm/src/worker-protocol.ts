// SPDX-License-Identifier: Apache-2.0
import type {
  AnalyzeOptions,
  AnalyzeResult,
  CheckOptions,
  CheckResult,
  CommonCompileOptions,
  DebugSvOptions,
  DebugSvResult,
  DiagramOptions,
  DiagramResult,
  LintOptions,
  LintResult,
  NsxDesignInput,
  SimulateOptions,
  SimulateResult,
  Smt2Result,
  VerifyOptions,
  VerifyResult,
} from './types.js';

export interface SerializableWorkerLoaderConfig {
  moduleJsPathOrUrl?: string;
  wasmPathOrUrl?: string;
  wasmBinary?: ArrayBuffer | Uint8Array;
}

export type WorkerMethodMap = {
  version: {
    params: Record<string, never>;
    result: string;
  };
  format: {
    params: { source: string };
    result: string;
  };
  check: {
    params: { input: NsxDesignInput; options?: CheckOptions };
    result: CheckResult;
  };
  compile: {
    params: { input: NsxDesignInput; options?: CheckOptions };
    result: CheckResult;
  };
  lint: {
    params: { input: NsxDesignInput; options?: LintOptions };
    result: LintResult;
  };
  analyze: {
    params: { input: NsxDesignInput; options?: AnalyzeOptions };
    result: AnalyzeResult;
  };
  verify: {
    params: { input: NsxDesignInput; options?: VerifyOptions };
    result: VerifyResult;
  };
  simulate: {
    params: { input: NsxDesignInput; options?: SimulateOptions };
    result: SimulateResult;
  };
  diagram: {
    params: { input: NsxDesignInput; options?: DiagramOptions };
    result: DiagramResult;
  };
  emitDebugSv: {
    params: { input: NsxDesignInput; options?: DebugSvOptions };
    result: DebugSvResult;
  };
  emitSmt2: {
    params: {
      filename: string;
      source: string;
      bound?: number;
      options?: CommonCompileOptions;
    };
    result: Smt2Result;
  };
};

export type WorkerMethodName = keyof WorkerMethodMap;

export interface WorkerRequestMessage<
  M extends WorkerMethodName = WorkerMethodName,
> {
  type: 'nsx-wasm-request';
  requestId: number;
  method: M;
  params: WorkerMethodMap[M]['params'];
  loaderConfig?: SerializableWorkerLoaderConfig;
}

export interface WorkerSuccessResponseMessage<
  M extends WorkerMethodName = WorkerMethodName,
> {
  type: 'nsx-wasm-response';
  requestId: number;
  ok: true;
  result: WorkerMethodMap[M]['result'];
}

export interface WorkerErrorResponseMessage {
  type: 'nsx-wasm-response';
  requestId: number;
  ok: false;
  error: {
    name: string;
    message: string;
    stack?: string;
  };
}

export type WorkerResponseMessage =
  | WorkerSuccessResponseMessage
  | WorkerErrorResponseMessage;
