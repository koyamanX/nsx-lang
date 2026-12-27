// SPDX-License-Identifier: Apache-2.0
import * as vscode from 'vscode';
import { buildNsxCodeLensSpecs } from './parser.js';

export class NsxCodeLensProvider implements vscode.CodeLensProvider {
  private readonly emitter = new vscode.EventEmitter<void>();
  public readonly onDidChangeCodeLenses = this.emitter.event;

  public refresh(): void {
    this.emitter.fire();
  }

  public dispose(): void {
    this.emitter.dispose();
  }

  public provideCodeLenses(document: vscode.TextDocument): vscode.CodeLens[] {
    const cfg = vscode.workspace.getConfiguration('nsx', document.uri);
    if (!cfg.get<boolean>('codeLens.enabled', true)) {
      return [];
    }
    const specs = buildNsxCodeLensSpecs(document.getText(), document.uri.fsPath);
    return specs.map((spec) => {
      const range = new vscode.Range(
        new vscode.Position(spec.line, spec.character),
        new vscode.Position(spec.endLine, spec.endCharacter),
      );
      return new vscode.CodeLens(range, {
        title: spec.title,
        command: spec.command,
        arguments: spec.arguments,
      });
    });
  }
}
