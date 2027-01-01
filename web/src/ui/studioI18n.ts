// SPDX-License-Identifier: Apache-2.0
import type { StudioLocale } from './tutorialData.js';

export interface StudioChromeCopy {
  docsBack: string;
  docsBackTip: string;
  sampleLabel: string;
  topLabel: string;
  topTip: string;
  formatBtn: string;
  formatTip: string;
  boundLabel: string;
  boundTip: string;
  proveLabel: string;
  proveTip: string;
  verifyBtn: string;
  verifyTip: string;
  cyclesLabel: string;
  cyclesTip: string;
  simBtn: string;
  simTip: string;
  cancelBtn: string;
  shareBtn: string;
  shareTip: string;
  guideToggleTip: string;
  addFileBtn: string;
  addFileTip: string;
  drawerDiag: string;
  drawerVerify: string;
  drawerSim: string;
  tabDiagram: string;
  tabWaveform: string;
  tabVisual: string;
  tabSv: string;
  svHeader: string;
  diagEmpty: string;
  verifyEmpty: string;
  simEmpty: string;
}

export const STUDIO_CHROME_COPY: Record<StudioLocale, StudioChromeCopy> = {
  ja: {
    docsBack: '← ドキュメント',
    docsBackTip: 'NSX 公式ドキュメントへ戻る',
    sampleLabel: 'サンプル',
    topLabel: '対象回路',
    topTip: '解析・形式検証・回路図表示の対象となる最上位モジュールを選択します',
    formatBtn: '整形',
    formatTip: '現在開いているファイルのコードインデント・書式を自動整形します (Shift+Alt+F)',
    boundLabel: '検査深さ',
    boundTip: '有界モデル検査（BMC）でリセットから何クロック先まで全入力パターンを調べるか',
    proveLabel: '証明',
    proveTip:
      'ON（k-帰納法）にすると、指定サイクルだけでなく全到達状態（無限サイクル）にわたってバグが起きないことを数学的に証明します',
    verifyBtn: '形式検証 (SMT)',
    verifyTip:
      '【SMT形式検証】テストベンチを書かずに「起こり得る全入力の組み合わせ」を数学的に網羅検査し、二重書き込みや範囲外アクセスを自動検出します',
    cyclesLabel: 'サイクル数',
    cyclesTip: 'シミュレーションを実行する最大クロックサイクル数',
    simBtn: '波形実行 (Sim)',
    simTip:
      '【4値シミュレーション】テストベンチを1クロックずつ動かし、信号の値（0/1/X/Z）の変化をタイムチャート波形で表示します',
    cancelBtn: '中止',
    shareBtn: 'URL共有',
    shareTip: '現在の全ファイルを圧縮してアドレスバーの URL に埋め込み、共有リンクを作成します',
    guideToggleTip: 'インタラクティブチュートリアルガイドを表示／非表示',
    addFileBtn: '+ ファイル',
    addFileTip: '仮想ソースファイルを追加',
    drawerDiag: '構文・Lint診断',
    drawerVerify: '形式検証 (SMT)',
    drawerSim: 'シミュレーション',
    tabDiagram: 'フロー・回路図',
    tabWaveform: '波形',
    tabVisual: '図 + 波形',
    tabSv: 'SystemVerilog (-O0)',
    svHeader: '1:1 可読 SystemVerilog 変換プレビュー (-O0 Debug)',
    diagEmpty: 'コンパイルエラーおよび Lint 品質警告（W5001〜W5005）はありません。',
    verifyEmpty:
      '【形式検証 (SMT) とは？】人間がテストパターンを書かなくても、内蔵の数理論理ソルバ（Bitwuzla）が「起こり得るすべての入力パターンの組み合わせ」を網羅検査し、二重書き込み競合やメモリ範囲外アクセスなどのバグがないかを判定します。「証明」にチェックを入れて「形式検証 (SMT)」を押してみてください（バグ検出時は自動で波形画面へ切り替わります）。',
    simEmpty:
      '【波形実行 (Sim) とは？】テストベンチ（simulation モジュール）の入力シナリオを1クロックずつ実際に動かし、各信号の4値（0 / 1 / 不定 X / ハイインピーダンス Z）の変化や _display ログを確認する機能です。「波形実行 (Sim)」を押すと自動で波形画面へ切り替わります。',
  },
  en: {
    docsBack: '← Docs',
    docsBackTip: 'Return to NSX Documentation',
    sampleLabel: 'Sample',
    topLabel: 'Top',
    topTip: 'Select the top-level module to analyze, formally verify, and visualize',
    formatBtn: 'Format',
    formatTip: 'Auto-format active NSX file (Shift+Alt+F)',
    boundLabel: 'Bound',
    boundTip: 'Cycle depth from reset for Bounded Model Checking (BMC)',
    proveLabel: 'Prove',
    proveTip:
      'Enable k-induction to mathematically prove safety across unbounded (infinite) clock cycles',
    verifyBtn: 'Verify (SMT)',
    verifyTip:
      'SMT Formal Verification: Exhaustively checks ALL possible input combinations with zero testbenches to catch write conflicts and memory hazards',
    cyclesLabel: 'Cycles',
    cyclesTip: 'Maximum clock cycles to run 4-state simulation',
    simBtn: 'Simulate',
    simTip:
      '4-State Simulation: Runs the simulation testbench cycle by cycle and plots 0/1/X/Z waveforms',
    cancelBtn: 'Cancel',
    shareBtn: 'Share URL',
    shareTip: 'Compress all virtual files into a shareable serverless #project= URL',
    guideToggleTip: 'Toggle interactive tutorial guide',
    addFileBtn: '+ File',
    addFileTip: 'Add virtual file',
    drawerDiag: 'Diagnostics',
    drawerVerify: 'Verification (SMT)',
    drawerSim: 'Simulation',
    tabDiagram: 'Flow / Diagram',
    tabWaveform: 'Waveform',
    tabVisual: 'Diagram & Wave',
    tabSv: '-O0 SystemVerilog',
    svHeader: '1:1 Readable SystemVerilog (-O0 Debug Preview)',
    diagEmpty: 'No compiler errors or W5xxx lint warnings.',
    verifyEmpty:
      'What is Verify (SMT)? Without writing any testbench, the built-in Bitwuzla SMT solver mathematically checks every possible input combination for write conflicts and memory hazards. Check "Prove" and click "Verify (SMT)"—if a bug is found, the view automatically switches to the counterexample waveform.',
    simEmpty:
      'What is Simulate? Executes your simulation testbench clock by clock to trace 4-state (0/1/X/Z) signal waveforms and _display logs. Click "Simulate" to run and automatically open the waveform view.',
  },
  zh: {
    docsBack: '← 文档',
    docsBackTip: '返回 NSX 官方文档',
    sampleLabel: '示例',
    topLabel: '顶层模块',
    topTip: '选择要分析、形式化验证与生成电路图的顶层模块',
    formatBtn: '格式化',
    formatTip: '自动格式化当前文件 (Shift+Alt+F)',
    boundLabel: '检验深度',
    boundTip: '有界模型检验（BMC）从复位起向前穷举检验的周期数',
    proveLabel: '证明',
    proveTip: '启用 k-归纳法，数学证明在无限时钟周期内绝不发生冲突隐患',
    verifyBtn: '形式验证 (SMT)',
    verifyTip: '【SMT 形式化验证】无需测试平台，穷举检验所有可能输入组合，自动捕获双重写冲突与越界访问',
    cyclesLabel: '仿真周期',
    cyclesTip: '四值仿真运行的最大时钟周期数',
    simBtn: '波形仿真 (Sim)',
    simTip: '【四值周期仿真】按周期运行测试平台并绘制 0/1/X/Z 信号波形',
    cancelBtn: '取消',
    shareBtn: '分享链接',
    shareTip: '将当前全部文件压缩编码至地址栏 URL 以便直接分享',
    guideToggleTip: '显示 / 隐藏交互式教程向导',
    addFileBtn: '+ 文件',
    addFileTip: '新建虚拟源文件',
    drawerDiag: '语法与 Lint',
    drawerVerify: '形式验证 (SMT)',
    drawerSim: '波形仿真',
    tabDiagram: '流程 / 电路图',
    tabWaveform: '波形',
    tabVisual: '图 + 波形',
    tabSv: 'SystemVerilog (-O0)',
    svHeader: '1:1 可读 SystemVerilog 转换预览 (-O0 Debug)',
    diagEmpty: '无编译错误或 W5001〜W5005 静态质量警告。',
    verifyEmpty:
      '【什么是形式验证 (SMT)？】无需编写测试激励，内置 Bitwuzla 求解器会自动穷举所有可能输入组合，检验是否存在双重写冲突或存储越界。勾选“证明”并点击“形式验证 (SMT)”即可体验（发现缺陷时将自动切换至反例波形视图）。',
    simEmpty:
      '【什么是波形仿真 (Sim)？】逐周期运行 simulation 测试平台，输出四值（0/1/X/Z）信号波形与 _display 日志。点击“波形仿真 (Sim)”将自动切换至波形视图。',
  },
};

function setText(doc: Document, id: string, text: string, tip?: string): void {
  const el = doc.getElementById(id);
  if (!el) return;
  el.textContent = text;
  if (tip !== undefined) {
    el.setAttribute('title', tip);
  }
}

function setTip(doc: Document, id: string, tip: string): void {
  const el = doc.getElementById(id);
  if (el) {
    el.setAttribute('title', tip);
  }
}

export function applyStudioChromeLocale(
  doc: Document,
  locale: StudioLocale,
): void {
  const c = STUDIO_CHROME_COPY[locale];
  if (doc.documentElement) {
    doc.documentElement.lang = locale === 'zh' ? 'zh-CN' : locale;
  }
  setText(doc, 'nsx-docs-back-link', c.docsBack, c.docsBackTip);
  setTip(doc, 'nsx-btn-tutorial-toggle', c.guideToggleTip);
  setText(doc, 'nsx-lbl-sample', c.sampleLabel);
  setText(doc, 'nsx-lbl-top', c.topLabel);
  setTip(doc, 'nsx-field-top', c.topTip);
  setText(doc, 'nsx-btn-format', c.formatBtn, c.formatTip);
  setText(doc, 'nsx-lbl-bound', c.boundLabel);
  setTip(doc, 'nsx-field-bound', c.boundTip);
  setText(doc, 'nsx-lbl-prove', c.proveLabel);
  setTip(doc, 'nsx-field-prove', c.proveTip);
  setText(doc, 'nsx-btn-verify', c.verifyBtn, c.verifyTip);
  setText(doc, 'nsx-lbl-cycles', c.cyclesLabel);
  setTip(doc, 'nsx-field-cycles', c.cyclesTip);
  setText(doc, 'nsx-btn-simulate', c.simBtn, c.simTip);
  setText(doc, 'nsx-btn-cancel', c.cancelBtn);
  setText(doc, 'nsx-btn-share', c.shareBtn, c.shareTip);
  setText(doc, 'nsx-btn-add-file', c.addFileBtn, c.addFileTip);
  setText(doc, 'nsx-lbl-drawer-diag', c.drawerDiag);
  setText(doc, 'nsx-lbl-drawer-verify', c.drawerVerify);
  setText(doc, 'nsx-lbl-drawer-sim', c.drawerSim);
  setText(doc, 'nsx-right-tab-diagram', c.tabDiagram);
  setText(doc, 'nsx-right-tab-waveform', c.tabWaveform);
  setText(doc, 'nsx-right-tab-visual', c.tabVisual);
  setText(doc, 'nsx-right-tab-sv', c.tabSv);
  setText(doc, 'nsx-lbl-sv-header', c.svHeader);
}
