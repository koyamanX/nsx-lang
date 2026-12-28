<!-- SPDX-License-Identifier: Apache-2.0 -->
# エディタ統合 & AI エージェント MCP ガイド

NSX 1.0 は、**VS Code（`vscode-nsx`）**・**Vim / Neovim（`editors/vim`）**・**Emacs（`editors/emacs`）** の3大エディタ統合と、AI コーディングエージェント向けの **Model Context Protocol サーバ（`nsx mcp`）** を公式提供しています。すべてのエディタ定義の構文ハイライトは正本 `specs/reserved-words.csv`（全271予約語）と100%自動同期されています。

---

## 1. Visual Studio Code（`vscode-nsx`）

`editors/vscode` は、`nsxd` LSP クライアント、ワンクリック CodeLens、および `@nsx/ui` ベースのインタラクティブ構造図＆4値波形ビューア（3方向クロスプローブ対応）を単一 `.vsix` に統合した公式拡張機能です。

### 主な機能

- **構文ハイライト**：`.nsx` / `.nsl`（`syntaxes/nsx.tmLanguage.json`）および `nsx.toml`（`syntaxes/nsx-toml.tmLanguage.json`）をフルサポート。
- **`nsxd` LSP 統合**：エラー回復付きリアルタイム診断（`spec_id` ＆ QuickFix 付き）、解決済みビット幅 `T / V / S` ホバー、定義ジャンプ、参照検索、シンボル一括リネーム、保存時自動整形（`nsx fmt`）。
- **ワンクリック CodeLens**：`declare` / `module` / `simulation` 宣言の直上に以下のアクションリンクを表示します：
  - `▶ Run Sim`（`nsx.runSim`）
  - `▶ Run Test`（`nsx.runTest`）
  - `✓ Verify (SMT)`（`nsx.runVerify`）
  - `◈ Show Diagram`（`nsx.showDiagram`）
- **3方向クロスプローブ**：**BLOCK / FSM / FLOW** 構造図パネル、4値（`0` / `1` / `X` / `Z`）波形ビューア（FSM 状態名デコード・構造体メンバ展開・SMT 反例マーカー付き）、およびエディタカーソル位置が相互にリアルタイム連動します。

### 設定一覧（`settings.json`）

| 設定キー | 既定値 | 説明 |
| --- | --- | --- |
| `nsx.path` | `"nsx"` | `nsx` CLI 実行ファイルのパス |
| `nsx.lsp.path` | `"nsxd"` | `nsxd` Language Server 実行ファイルのパス |
| `nsx.codeLens.enabled` | `true` | モジュール宣言上の CodeLens 表示を有効化 |
| `nsx.verify.bound` | `20` | `NSX: Verify Module (SMT)` の既定展開サイクル数 `--bound K` |
| `nsx.sim.maxCycles` | `1000` | 対話シミュレーションの最大実行サイクル数 `--max-cycles N` |
| `nsx.crossProbe.followCursor` | `true` | エディタカーソル移動を開いている構造図・波形パネルへ自動同期 |

### `.vsix` のビルドとインストール

```sh
npm --prefix packages/ui ci && npm --prefix packages/ui run build
cd editors/vscode
npm ci && npm run package
code --install-extension vscode-nsx-1.0.0.vsix
```

---

## 2. Vim / Neovim（`editors/vim`）

`editors/vim` は `*.nsx` / `*.nsl` の自動ファイルタイプ検出（`filetype=nsx`）、構文ハイライト、ブロックインデント、および `:NsxFormat` コマンドを提供します。

### プラグイン導入

- **標準パッケージ（`~/.vim/pack`）**：
  ```sh
  mkdir -p ~/.vim/pack/nsx/start
  ln -s /path/to/nsx-lang/editors/vim ~/.vim/pack/nsx/start/vim-nsx
  ```
- **Neovim（`lazy.nvim`）**：
  ```lua
  {
    dir = "/path/to/nsx-lang/editors/vim",
    name = "nsx.vim",
    ft = { "nsx" },
  }
  ```

### Neovim 0.11+ での `nsxd` LSP 設定（`vim.lsp.config`）

```lua
vim.lsp.config("nsxd", {
  cmd = { "nsxd", "--stdio" },
  filetypes = { "nsx" },
  root_markers = { "nsx.toml", ".git" },
})
vim.lsp.enable("nsxd")
```

LSP 接続中は `:lua vim.lsp.buf.format()` でバッファ全体または選択範囲を `nsx fmt` 整形でき、LSP 非接続時も `:NsxFormat` コマンドでプロジェクトの整形を実行できます。

---

## 3. Emacs（`editors/emacs/nsx-mode.el`）

`nsx-mode.el` は `prog-mode` 派生のメジャーモードで、`eglot` 向けの `nsxd --stdio` 自動登録と `M-x nsx-format-buffer`（`C-c C-f`）を内蔵しています。

### Emacs 29+（`use-package` + `eglot`）設定例

```elisp
(use-package nsx-mode
  :load-path "/path/to/nsx-lang/editors/emacs"
  :mode ("\\.nsx\\'" "\\.nsl\\'")
  :custom
  (nsx-executable "nsx")
  (nsx-lsp-executable "nsxd")
  :hook
  (nsx-mode . eglot-ensure))
```

---

## 4. AI エージェント連携 `nsx mcp` サーバ

`nsx mcp` は、標準入出力上で動作する JSON-RPC 2.0（改行区切り JSON 行および `Content-Length` フレーミング両対応）の **Model Context Protocol（MCP）** サーバです（`CLI-1.9-001`〜`CLI-1.9-004`）。外部ファイルやネットワークに一切依存せず、`nsx` バイナリ単体で起動します。

### MCP クライアント設定例（Claude Desktop / Cursor / VS Code 等）

```json
{
  "mcpServers": {
    "nsx": {
      "command": "nsx",
      "args": ["mcp"]
    }
  }
}
```

### 公開される全7ツールの機能リファレンス

回路解析系の6ツール（`nsx_check`〜`nsx_ppa`）はすべて、**ディスク書き込み不要のインライン仮想ソース**（単一文字列 `source` または複数ファイル配列 `files: [{path, content}]`）と、**実ワークスペース指定**（`path` または `manifest_dir`）の両方を受け付けます。

| MCP ツール名 | 主な入力パラメータ | 返却される `structuredContent` の内容 |
| --- | --- | --- |
| **`nsx_spec_lookup`** | `id`（例 `"NSX-3.2-018"`）、`category`（`"NSX"` / `"EBNF"` / `"CLI"`）、`section`、`query`、`limit` | バイナリ内蔵の全898仕様項目から検索した仕様番号・章節・要求タグ・仕様本文・代表適合試験パス |
| **`nsx_check`** | `source` / `files` / `path` / `manifest_dir`, `top`, `compat` | 構文・意味検査の合否、仕様番号 `spec_id` と自動修正案 `fixits` 付きの診断一覧 |
| **`nsx_lint`** | `source` / `files` / `path` / `manifest_dir`, `deny_warnings` | `W5001`〜`W5005` 静的品質警告と明示幅変換等の `fixits` 編集案 |
| **`nsx_verify`** | `source` / `files` / `path` / `manifest_dir`, `top`, `bound`, `prove`, `include_wave` | `SAFE` / `PROVED` / `VIOLATED` 判定、違反時の `V6001`〜`V6005` 反例サイクル・信号値トレース・波形 JSON |
| **`nsx_test`** | `source` / `files` / `path` / `manifest_dir`, `filter`, `max_cycles`, `include_coverage`（既定 `true`）, `include_wave` | `simulation` テストの合否・`_display` 出力・行/ガード/FSM カバレッジ集計・波形 JSON |
| **`nsx_diagram`** | `source` / `files` / `path` / `manifest_dir`, `top`, `kind`（`block`/`fsm`/`flow`）, `format`（`json`/`mermaid`/`svg`） | 指定形式の回路構造図データとノード・辺のソース位置マップ |
| **`nsx_ppa`** | `source` / `files` / `path` / `manifest_dir`, `top` | Yosys 合成によるゲートセル数・FF/メモリビット数・NSX 信号名逆対応付け付き最大組み合わせ論理段数 |

### AI エージェント推奨の自律 RTL 設計ループ

```mermaid
flowchart LR
    Spec["1. nsx_spec_lookup (構文・仕様確認)"] --> Check["2. nsx_check & nsx_lint (Fix-it で警告ゼロ化)"]
    Check --> Verify["3. nsx_verify prove=true (V6001〜V6005 非有界証明)"]
    Verify --> Test["4. nsx_test include_coverage=true (機能シミュレーション & カバレッジ)"]
    Test --> PPA["5. nsx_ppa & nsx_diagram (論理段数・構造確認)"]
```

この5ステップをインライン `source` / `files` 上で回すことで、AI エージェントはワークスペースに未検証コードを書き出す前に、**構文・Lint・非有界 SMT 安全性・機能カバレッジ・論理段数のすべてを検証した高品質な NSX 回路**を生成できます。
