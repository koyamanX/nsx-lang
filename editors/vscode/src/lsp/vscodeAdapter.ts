// SPDX-License-Identifier: Apache-2.0
import * as vscode from 'vscode';
import type { NsxdStdioClient } from './nsxdClient.js';
import type {
  LspCompletionItem,
  LspDiagnostic,
  LspDocumentSymbol,
  LspLocation,
  LspPosition,
  LspPublishDiagnosticsParams,
  LspRange,
  LspTextEdit,
  LspWorkspaceEdit,
} from './types.js';

const NSX_DOCUMENT_SELECTOR: vscode.DocumentSelector = [
  { scheme: 'file', language: 'nsx' },
];

function toLspPosition(pos: vscode.Position): LspPosition {
  return { line: pos.line, character: pos.character };
}

function toLspRange(range: vscode.Range): LspRange {
  return {
    start: toLspPosition(range.start),
    end: toLspPosition(range.end),
  };
}

function toVsPosition(pos: LspPosition): vscode.Position {
  return new vscode.Position(pos.line, pos.character);
}

function toVsRange(range: LspRange): vscode.Range {
  return new vscode.Range(toVsPosition(range.start), toVsPosition(range.end));
}

function toVsLocation(loc: LspLocation): vscode.Location {
  return new vscode.Location(vscode.Uri.parse(loc.uri), toVsRange(loc.range));
}

function toVsTextEdit(ed: LspTextEdit): vscode.TextEdit {
  return new vscode.TextEdit(toVsRange(ed.range), ed.newText);
}

function toVsWorkspaceEdit(edit: LspWorkspaceEdit | null | undefined): vscode.WorkspaceEdit {
  const wsEdit = new vscode.WorkspaceEdit();
  if (!edit?.changes) return wsEdit;
  for (const [uriStr, edits] of Object.entries(edit.changes)) {
    const uri = vscode.Uri.parse(uriStr);
    wsEdit.set(uri, edits.map(toVsTextEdit));
  }
  return wsEdit;
}

function toVsSeverity(lspSeverity: number | undefined): vscode.DiagnosticSeverity {
  if (lspSeverity === 1) return vscode.DiagnosticSeverity.Error;
  if (lspSeverity === 2) return vscode.DiagnosticSeverity.Warning;
  if (lspSeverity === 3) return vscode.DiagnosticSeverity.Information;
  return vscode.DiagnosticSeverity.Hint;
}

function toVsDiagnostic(diag: LspDiagnostic): vscode.Diagnostic {
  const vsDiag = new vscode.Diagnostic(
    toVsRange(diag.range),
    diag.message,
    toVsSeverity(diag.severity),
  );
  if (diag.code !== undefined) vsDiag.code = diag.code;
  vsDiag.source = diag.source ?? 'nsxd';
  return vsDiag;
}

function fromVsDiagnostic(diag: vscode.Diagnostic): LspDiagnostic {
  const code =
    typeof diag.code === 'object' && diag.code !== null ? diag.code.value : diag.code;
  return {
    range: toLspRange(diag.range),
    message: diag.message,
    ...(code !== undefined ? { code } : {}),
    ...(diag.source ? { source: diag.source } : {}),
  };
}

function toVsDocumentSymbol(sym: LspDocumentSymbol): vscode.DocumentSymbol {
  const kindIndex = Math.max(0, (sym.kind ?? 13) - 1);
  const ds = new vscode.DocumentSymbol(
    sym.name,
    sym.detail ?? '',
    kindIndex as vscode.SymbolKind,
    toVsRange(sym.range),
    toVsRange(sym.selectionRange),
  );
  if (sym.children && sym.children.length > 0) {
    ds.children = sym.children.map(toVsDocumentSymbol);
  }
  return ds;
}

function toVsCompletionItem(item: LspCompletionItem): vscode.CompletionItem {
  const kindIndex = item.kind ? Math.max(0, item.kind - 1) : undefined;
  const ci = new vscode.CompletionItem(
    item.label,
    kindIndex as vscode.CompletionItemKind | undefined,
  );
  if (item.detail) ci.detail = item.detail;
  if (typeof item.documentation === 'string') {
    ci.documentation = item.documentation;
  } else if (item.documentation?.value) {
    ci.documentation = new vscode.MarkdownString(item.documentation.value);
  }
  if (item.textEdit) {
    ci.range = toVsRange(item.textEdit.range);
    ci.insertText = item.textEdit.newText;
  } else if (item.insertText) {
    ci.insertText = item.insertText;
  }
  return ci;
}

export function applyPublishedDiagnostics(
  collection: vscode.DiagnosticCollection,
  params: LspPublishDiagnosticsParams,
): void {
  const uri = vscode.Uri.parse(params.uri);
  collection.set(uri, params.diagnostics.map(toVsDiagnostic));
}

export function syncOpenNsxDocuments(client: NsxdStdioClient): void {
  if (!client.isRunning()) return;
  for (const doc of vscode.workspace.textDocuments) {
    if (doc.languageId === 'nsx' && doc.uri.scheme === 'file') {
      client.didOpen(doc.uri.toString(), 'nsx', doc.version, doc.getText());
    }
  }
}

function registerDocumentSyncListeners(client: NsxdStdioClient): vscode.Disposable[] {
  return [
    vscode.workspace.onDidOpenTextDocument((doc) => {
      if (doc.languageId === 'nsx' && doc.uri.scheme === 'file') {
        client.didOpen(doc.uri.toString(), 'nsx', doc.version, doc.getText());
      }
    }),
    vscode.workspace.onDidChangeTextDocument((ev) => {
      if (ev.document.languageId !== 'nsx' || ev.document.uri.scheme !== 'file') return;
      if (ev.contentChanges.length === 0) return;
      const changes = ev.contentChanges.map((ch) => ({
        range: toLspRange(ch.range),
        text: ch.text,
      }));
      client.didChange(ev.document.uri.toString(), ev.document.version, changes);
    }),
    vscode.workspace.onDidSaveTextDocument((doc) => {
      if (doc.languageId === 'nsx' && doc.uri.scheme === 'file') {
        client.didSave(doc.uri.toString(), doc.getText());
      }
    }),
    vscode.workspace.onDidCloseTextDocument((doc) => {
      if (doc.languageId === 'nsx' && doc.uri.scheme === 'file') {
        client.didClose(doc.uri.toString());
      }
    }),
  ];
}

function registerNavigationAndSymbolProviders(client: NsxdStdioClient): vscode.Disposable[] {
  return [
    vscode.languages.registerHoverProvider(NSX_DOCUMENT_SELECTOR, {
      async provideHover(doc, pos) {
        const hover = await client.hover(doc.uri.toString(), toLspPosition(pos));
        if (!hover) return null;
        const text =
          typeof hover.contents === 'string' ? hover.contents : hover.contents.value;
        const md = new vscode.MarkdownString(text);
        return new vscode.Hover(md, hover.range ? toVsRange(hover.range) : undefined);
      },
    }),
    vscode.languages.registerDefinitionProvider(NSX_DOCUMENT_SELECTOR, {
      async provideDefinition(doc, pos) {
        const res = await client.definition(doc.uri.toString(), toLspPosition(pos));
        if (!res) return null;
        return Array.isArray(res) ? res.map(toVsLocation) : toVsLocation(res);
      },
    }),
    vscode.languages.registerReferenceProvider(NSX_DOCUMENT_SELECTOR, {
      async provideReferences(doc, pos, ctx) {
        const locs = await client.references(
          doc.uri.toString(),
          toLspPosition(pos),
          ctx.includeDeclaration,
        );
        return locs.map(toVsLocation);
      },
    }),
    vscode.languages.registerDocumentSymbolProvider(NSX_DOCUMENT_SELECTOR, {
      async provideDocumentSymbols(doc) {
        const syms = await client.documentSymbols(doc.uri.toString());
        return syms.map(toVsDocumentSymbol);
      },
    }),
  ];
}

function registerEditingProviders(client: NsxdStdioClient): vscode.Disposable[] {
  return [
    vscode.languages.registerCompletionItemProvider(
      NSX_DOCUMENT_SELECTOR,
      {
        async provideCompletionItems(doc, pos) {
          const items = await client.completion(doc.uri.toString(), toLspPosition(pos));
          return items.map(toVsCompletionItem);
        },
      },
      '.',
      '_',
    ),
    vscode.languages.registerRenameProvider(NSX_DOCUMENT_SELECTOR, {
      async prepareRename(doc, pos) {
        const prep = await client.prepareRename(doc.uri.toString(), toLspPosition(pos));
        if (!prep) throw new Error('Symbol at cursor cannot be renamed.');
        if ('range' in prep) {
          return {
            range: toVsRange(prep.range),
            placeholder: prep.placeholder ?? doc.getText(toVsRange(prep.range)),
          };
        }
        return toVsRange(prep);
      },
      async provideRenameEdits(doc, pos, newName) {
        const edit = await client.rename(doc.uri.toString(), toLspPosition(pos), newName);
        return toVsWorkspaceEdit(edit);
      },
    }),
    vscode.languages.registerCodeActionsProvider(
      NSX_DOCUMENT_SELECTOR,
      {
        async provideCodeActions(doc, range, ctx) {
          const actions = await client.codeActions(
            doc.uri.toString(),
            toLspRange(range),
            ctx.diagnostics.map(fromVsDiagnostic),
          );
          return actions.map((act) => {
            const ca = new vscode.CodeAction(act.title, vscode.CodeActionKind.QuickFix);
            if (act.isPreferred) ca.isPreferred = true;
            if (act.edit) ca.edit = toVsWorkspaceEdit(act.edit);
            return ca;
          });
        },
      },
      { providedCodeActionKinds: [vscode.CodeActionKind.QuickFix] },
    ),
    vscode.languages.registerDocumentFormattingEditProvider(NSX_DOCUMENT_SELECTOR, {
      async provideDocumentFormattingEdits(doc, opts) {
        const edits = await client.formatting(
          doc.uri.toString(),
          opts.tabSize,
          opts.insertSpaces,
        );
        return edits.map(toVsTextEdit);
      },
    }),
    vscode.languages.registerDocumentRangeFormattingEditProvider(NSX_DOCUMENT_SELECTOR, {
      async provideDocumentRangeFormattingEdits(doc, range, opts) {
        const edits = await client.rangeFormatting(
          doc.uri.toString(),
          toLspRange(range),
          opts.tabSize,
          opts.insertSpaces,
        );
        return edits.map(toVsTextEdit);
      },
    }),
  ];
}

export function registerNsxdVsCodeProviders(client: NsxdStdioClient): vscode.Disposable {
  return vscode.Disposable.from(
    ...registerDocumentSyncListeners(client),
    ...registerNavigationAndSymbolProviders(client),
    ...registerEditingProviders(client),
  );
}
