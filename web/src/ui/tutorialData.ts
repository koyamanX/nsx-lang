// SPDX-License-Identifier: Apache-2.0
import type { DiagramKind } from '@nsx/ui';
import type { DrawerTabId, RightViewMode } from './domRefs.js';

export type StudioLocale = 'ja' | 'en' | 'zh';
export type TutorialModeId = 'off' | 'quickstart' | 'nsx-basics';

export interface TutorialViewPreset {
  rightView?: RightViewMode;
  drawerTab?: DrawerTabId;
  diagramKind?: DiagramKind;
}

export type TutorialStepAction =
  | { kind: 'crossprobe-demo'; rightView?: RightViewMode }
  | {
      kind: 'run-verify';
      sampleId?: string;
      prove?: boolean;
      rightViewAfter?: RightViewMode;
    }
  | {
      kind: 'run-sim';
      sampleId?: string;
      diagramKind?: DiagramKind;
      rightViewAfter?: RightViewMode;
    }
  | { kind: 'share-demo' };

export interface TutorialStepText {
  title: string;
  body: string;
  actionLabel: string;
}

export interface TutorialStepSpec {
  id: string;
  highlightIds: readonly string[];
  autoLoadSampleId?: string;
  enterView?: TutorialViewPreset;
  action: TutorialStepAction;
  copy: Record<StudioLocale, TutorialStepText>;
}

export interface TutorialUiChromeText {
  modeAria: string;
  modeOff: string;
  modeQuickstart: string;
  modeBasics: string;
  guideToggleBtn: string;
  prevBtn: string;
  nextBtn: string;
  closeBtn: string;
  stepCounter: (idx: number, total: number) => string;
}

export const TUTORIAL_UI_CHROME: Record<StudioLocale, TutorialUiChromeText> = {
  ja: {
    modeAria: 'チュートリアルモード選択',
    modeOff: 'モード: フリー編集',
    modeQuickstart: '🎓 使い方ガイド (全6ステップ)',
    modeBasics: '📘 NSX 基礎ハンズオン (全7章)',
    guideToggleBtn: '使い方',
    prevBtn: '◀ 前へ',
    nextBtn: '次へ ▶',
    closeBtn: '✕ 閉じる',
    stepCounter: (i, n) => `ステップ ${i} / ${n}`,
  },
  en: {
    modeAria: 'Tutorial Mode',
    modeOff: 'Mode: Free Editor',
    modeQuickstart: '🎓 How-to-Use Tour (6 Steps)',
    modeBasics: '📘 NSX Basics Hands-On (7 Lessons)',
    guideToggleBtn: 'Guide',
    prevBtn: '◀ Prev',
    nextBtn: 'Next ▶',
    closeBtn: '✕ Close',
    stepCounter: (i, n) => `Step ${i} / ${n}`,
  },
  zh: {
    modeAria: '教程模式选择',
    modeOff: '模式：自由编辑',
    modeQuickstart: '🎓 使用向导（共 6 步）',
    modeBasics: '📘 NSX 基础实战（共 7 课）',
    guideToggleBtn: '使用向导',
    prevBtn: '◀ 上一步',
    nextBtn: '下一步 ▶',
    closeBtn: '✕ 关闭',
    stepCounter: (i, n) => `第 ${i} / ${n} 步`,
  },
};

export const QUICKSTART_TOUR_STEPS: readonly TutorialStepSpec[] = [
  {
    id: 'qs-1-overview',
    highlightIds: ['nsx-editor-host', 'nsx-right-content'],
    enterView: { rightView: 'split', drawerTab: 'diagnostics', diagramKind: 'activity' },
    action: { kind: 'crossprobe-demo', rightView: 'diagram' },
    copy: {
      ja: {
        title: '① 画面の見方：コードを書くと動作フロー図と SystemVerilog が自動生成',
        body: '左が NSX エディタ、右が「動作フロー図（ACTIVITY）・波形・SystemVerilog」です。横バーは毎クロックの並列実行、ひし形（◇）は条件分岐、緑枠（:=）は次のクロック更新、青枠（=）は常時計算を表します（上部の ACTIVITY / BLOCK / FSM / FLOW で図の種類も切替可能）。',
        actionLabel: '▶ 動作フロー図を拡大表示して連動を確認',
      },
      en: {
        title: '1. Layout Overview: Live Editor, Activity Flowchart & SystemVerilog',
        body: 'Edit NSX on the left; the right pane updates the Activity Flowchart (ACTIVITY) and SystemVerilog live. Parallel bars show concurrent cycle lanes, diamonds (◇) show guards, green boxes (:=) show next-clock register updates, and blue boxes (=) show combinational logic.',
        actionLabel: '▶ Focus Activity Flowchart & Highlight Source',
      },
      zh: {
        title: '① 界面概览：编写代码实时生成行为流程图与 SystemVerilog',
        body: '左侧为 NSX 编辑器，右侧实时生成“行为流程图（ACTIVITY）/ 波形 / SystemVerilog”。横条代表每周期并行分支，菱形（◇）代表条件判断，绿框（:=）代表下一时钟寄存器更新，蓝框（=）代表组合逻辑。',
        actionLabel: '▶ 放大查看行为流程图与源码联动',
      },
    },
  },
  {
    id: 'qs-2-sv',
    highlightIds: ['nsx-right-tab-sv', 'nsx-sv-pane'],
    enterView: { rightView: 'sv' },
    action: { kind: 'crossprobe-demo', rightView: 'sv' },
    copy: {
      ja: {
        title: '② 1:1 可読 SystemVerilog へのリアルタイム変換',
        body: '右画面を「SystemVerilog (-O0)」に切り替えました。NSX の階層・信号名・状態機械が1対1でそのまま読める標準 SystemVerilog に変換され、既存の FPGA / ASIC 合成ツールへそのまま渡せます。',
        actionLabel: '▶ NSX 行に対応する SV を確認',
      },
      en: {
        title: '2. Real-Time 1:1 Readable SystemVerilog Conversion',
        body: 'The right pane switched to "-O0 SystemVerilog". NSX hierarchy, signal names, and FSM states map 1-to-1 into clean SystemVerilog ready for standard FPGA/ASIC tools.',
        actionLabel: '▶ Inspect Corresponding NSX Line',
      },
      zh: {
        title: '② 实时转换为 1:1 高可读 SystemVerilog',
        body: '右侧已自动切换至“SystemVerilog (-O0)”。NSX 的层次、信号名与状态机被 1:1 转换为易读的标准 SystemVerilog，可直接交由既有 FPGA/ASIC 工具综合。',
        actionLabel: '▶ 查看对应 NSX 源码位置',
      },
    },
  },
  {
    id: 'qs-3-verify-explain',
    highlightIds: ['nsx-btn-verify', 'nsx-field-prove', 'nsx-console-drawer'],
    enterView: { rightView: 'sv', drawerTab: 'verify' },
    action: { kind: 'run-verify', sampleId: 'counter', prove: true },
    copy: {
      ja: {
        title: '③ 「形式検証 (SMT)」とは？ テスト作成なしで全入力パターンを数学証明',
        body: '通常のテストは自分が書いた入力しか試せませんが、「形式検証 (SMT)」は内蔵の数理ソルバ（Bitwuzla）で起こり得る全入力の組み合わせを網羅検査します。「証明」を ON にすると何億クロック先まで二重書き込み等のバグが起きないことを証明（PROVED）します。',
        actionLabel: '▶ 形式検証（証明）を実行',
      },
      en: {
        title: '3. What is "Verify (SMT)"? Mathematical Proof Across All Possible Inputs',
        body: 'Unlike manual tests that check only a few inputs, "Verify (SMT)" uses the built-in Bitwuzla solver to check ALL possible input combinations. Turning on "Prove" mathematically proves safety across infinite clock cycles (PROVED).',
        actionLabel: '▶ Run Unbounded SMT Proof',
      },
      zh: {
        title: '③ 什么是“形式验证 (SMT)”？零测试代码穷举数学证明',
        body: '普通测试只能检查人工编写的少数输入，而“形式验证 (SMT)”利用内置 Bitwuzla 求解器数学穷举所有可能输入组合。开启“无界证明”可证明无限周期内绝无冲突（PROVED）。',
        actionLabel: '▶ 运行无界 SMT 形式证明',
      },
    },
  },
  {
    id: 'qs-4-counterexample-wave',
    highlightIds: ['nsx-btn-verify', 'nsx-right-tab-waveform', 'nsx-visual-host'],
    enterView: { rightView: 'sv', drawerTab: 'verify' },
    action: { kind: 'run-verify', sampleId: 'smt-conflict', prove: false, rightViewAfter: 'waveform' },
    copy: {
      ja: {
        title: '④ バグの自動発見と「反例波形」画面への自動遷移',
        body: 'もし同時に同じレジスタへ書き込むバグがあると、SMT が VIOLATED（違反）を検出し、今見ている SystemVerilog 画面から自動的に「波形」画面へ切り替わってバグが起きる最短サイクル（赤線）を表示します。',
        actionLabel: '▶ バグ検出 → 波形画面への自動遷移を体験',
      },
      en: {
        title: '4. Bug Detection & Automatic Transition to Counterexample Waveform',
        body: 'When a circuit has a dual-write bug, SMT reports VIOLATED and automatically transitions from the SystemVerilog view straight to the Waveform screen at the exact red violation cycle.',
        actionLabel: '▶ Catch Bug & Auto-Switch to Waveform',
      },
      zh: {
        title: '④ 自动捕获缺陷并自动跳转至“反例波形”视图',
        body: '当电路存在并行双重写缺陷时，SMT 会报告 VIOLATED，并从当前 SystemVerilog 界面自动跳转至“波形”视图，用红线标出最短违例周期。',
        actionLabel: '▶ 体验缺陷检测与自动跳转波形',
      },
    },
  },
  {
    id: 'qs-5-simulate-explain',
    highlightIds: ['nsx-btn-simulate', 'nsx-field-cycles', 'nsx-visual-host'],
    enterView: { drawerTab: 'sim' },
    action: {
      kind: 'run-sim',
      sampleId: 'fsm-uart',
      diagramKind: 'fsm',
      rightViewAfter: 'visual',
    },
    copy: {
      ja: {
        title: '⑤ 「波形実行 (Sim)」とは？ テストベンチで回路を動かしタイムチャート表示',
        body: '「波形実行 (Sim)」はテストベンチ（simulation モジュール）を1クロックずつ実際に動かし、信号の値（0 / 1 / 不定 X / Z）や状態機械の状態名（TX_IDLE → TX_START...）が変化する様子を波形で確認する機能です（実行すると自動で波形画面へ切り替わります）。',
        actionLabel: '▶ UART を動かして FSM 図 + 波形を表示',
      },
      en: {
        title: '5. What is "Simulate"? Run Testbenches & View Cycle Waveforms',
        body: '"Simulate" runs your simulation testbench clock by clock so you can inspect 4-state (0/1/X/Z) signal transitions, symbolic FSM state names (TX_IDLE → TX_START...), and _display logs—automatically opening the waveform view.',
        actionLabel: '▶ Simulate UART & View FSM + Waveforms',
      },
      zh: {
        title: '⑤ 什么是“波形仿真 (Sim)”？逐周期运行测试平台查看时序波形',
        body: '“波形仿真 (Sim)”逐周期运行测试平台，直观展示信号四值（0/1/X/Z）变化、状态机符号状态名（TX_IDLE → TX_START...）与 _display 日志，并自动切换至波形界面。',
        actionLabel: '▶ 仿真 UART 并查看 FSM 图 + 波形',
      },
    },
  },
  {
    id: 'qs-6-crossprobe-share',
    highlightIds: ['nsx-visual-host', 'nsx-btn-share'],
    enterView: { rightView: 'split' },
    action: { kind: 'share-demo' },
    copy: {
      ja: {
        title: '⑥ 3方向クロスプローブ & サーバ不要の URL 共有',
        body: '回路図のノードや波形の信号名をクリックすると、対応する左のソース行へ即座にジャンプします。「URL共有」を押せば、複数ファイルを含む回路全体を URL 1本にして共有できます。',
        actionLabel: '▶ 共有 URL を作成する',
      },
      en: {
        title: '6. 3-Way Cross-Probing & Serverless URL Sharing',
        body: 'Click any diagram node or waveform signal row to jump straight to its NSX source line. Click "Share URL" to pack your multi-file workspace into a single link.',
        actionLabel: '▶ Create Shareable URL',
      },
      zh: {
        title: '⑥ 三向联动交叉探测与免服务器链接分享',
        body: '点击电路图节点或波形信号行即可直接跳转至对应源码行；点击“分享链接”可将整个多文件工程打包为一条 URL。',
        actionLabel: '▶ 生成分享链接',
      },
    },
  },
];

export const NSX_BASICS_HANDSON_STEPS: readonly TutorialStepSpec[] = [
  {
    id: 'basics-0-hello',
    highlightIds: ['nsx-editor-host', 'nsx-btn-simulate'],
    autoLoadSampleId: 'hello-blink',
    enterView: { rightView: 'diagram', diagramKind: 'activity', drawerTab: 'sim' },
    action: { kind: 'run-sim', sampleId: 'hello-blink', diagramKind: 'activity', rightViewAfter: 'visual' },
    copy: {
      ja: {
        title: '第0章：Hello World と最小の Lチカ回路（BlinkLed）',
        body: 'ここから1つの Lチカ回路を段階的に育てていきます！まずは led = led_r（常時出力）と func toggle（led_r := ~led_r）だけの最小1ビット Lチカを動かして、点滅波形を見てみましょう。',
        actionLabel: '▶ Hello World & Lチカ波形を実行',
      },
      en: {
        title: 'Chapter 0: Hello World & Minimal 1-Bit LED Blinker (BlinkLed)',
        body: 'Let us progressively grow an LED blinker step by step! Start with the minimal 1-bit BlinkLed (led = led_r and func toggle) and simulate its 0 -> 1 -> 0 -> 1 waveform.',
        actionLabel: '▶ Run Hello World & LED Blink Waveforms',
      },
      zh: {
        title: '第 0 章：Hello World 与最小 1 位 LED 闪烁电路（BlinkLed）',
        body: '我们将循序渐进扩展这颗 LED 电路！先运行仅含 led = led_r 与 func toggle 的最简 1 位闪烁电路，观察 0→1→0→1 波形。',
        actionLabel: '▶ 运行 Hello World 与闪烁波形',
      },
    },
  },
  {
    id: 'basics-1-comb',
    highlightIds: ['nsx-editor-host', 'nsx-btn-simulate'],
    autoLoadSampleId: 'led-priority',
    enterView: { rightView: 'diagram', diagramKind: 'activity', drawerTab: 'sim' },
    action: { kind: 'run-sim', sampleId: 'led-priority', diagramKind: 'activity', rightViewAfter: 'visual' },
    copy: {
      ja: {
        title: '第1章：4ビット LED パターンと優先スイッチ（組み合わせ回路・alt）',
        body: 'LED を4ビットに拡張し、強制消灯（force_off）・全点灯テスト（lamp_test）・反転（invert）を「alt」の優先チェーンで安全に切り替えました。右のフロー図の縦に連なるひし形を確認して波形実行しましょう。',
        actionLabel: '▶ 優先スイッチ付き4ビット LED を波形実行',
      },
      en: {
        title: 'Chapter 1: 4-LED Patterns & Priority Override Switches (alt)',
        body: 'Expanded to 4 LEDs with force_off, lamp_test, and invert prioritized safely via an "alt" diamond cascade. Inspect the flowchart and simulate all switch combinations!',
        actionLabel: '▶ Simulate Priority 4-LED Controller',
      },
      zh: {
        title: '第 1 章：4 位 LED 图案与优先级开关（组合逻辑与 alt）',
        body: '扩展至 4 颗 LED，并用“alt”优先级链安全管理紧急灭灯、全亮测试与反相开关。查看右侧纵向菱形链并运行波形仿真。',
        actionLabel: '▶ 仿真带优先级开关的 4 位 LED',
      },
    },
  },
  {
    id: 'basics-2-timer',
    highlightIds: ['nsx-editor-host', 'nsx-btn-verify'],
    autoLoadSampleId: 'led-timer',
    enterView: { rightView: 'diagram', diagramKind: 'activity', drawerTab: 'verify' },
    action: { kind: 'run-sim', sampleId: 'led-timer', diagramKind: 'activity', rightViewAfter: 'visual' },
    copy: {
      ja: {
        title: '第2章：自動点滅タイマと制御端子（reg・func_in / func_out）',
        body: 'クロックを数えて自動点滅するタイマを追加しました！set_period(new_period) で点滅速度を設定し、反転時に blinked(led) イベントを通知します。自動点滅の波形を見てみましょう。',
        actionLabel: '▶ 自動点滅タイマを波形実行',
      },
      en: {
        title: 'Chapter 2: Automatic Blink Timer & Control Ports (func_in / func_out)',
        body: 'Added a clock-dividing timer that blinks automatically! set_period() configures speed and blinked() notifies flip events. Run Simulate to watch automatic blinking.',
        actionLabel: '▶ Simulate Automatic Blink Timer',
      },
      zh: {
        title: '第 2 章：自动闪烁定时器与控制端口（func_in / func_out）',
        body: '加入了分频计数定时器以自动闪烁！通过 set_period() 设定周期并在翻转时触发 blinked() 通知。点击查看自动闪烁波形。',
        actionLabel: '▶ 仿真自动闪烁定时器',
      },
    },
  },
  {
    id: 'basics-3-fsm',
    highlightIds: ['nsx-visual-host', 'nsx-btn-simulate'],
    autoLoadSampleId: 'led-mode-fsm',
    enterView: { rightView: 'diagram', diagramKind: 'fsm', drawerTab: 'sim' },
    action: { kind: 'run-sim', sampleId: 'led-mode-fsm', diagramKind: 'fsm', rightViewAfter: 'visual' },
    copy: {
      ja: {
        title: '第3章：ボタンを押すたびに切り替わる4モード LED（state_name / goto）',
        body: '右画面を「FSM（状態遷移図）」に切り替えました！ボタンを押すたびに MODE_OFF → MODE_SLOW → MODE_FAST → MODE_SOLID と巡回します。波形実行で状態名と点滅速度の変化を確認しましょう。',
        actionLabel: '▶ 4モード切替 LED を波形実行',
      },
      en: {
        title: 'Chapter 3: 4-Mode LED Controller (state_name / goto FSM)',
        body: 'Switched to the FSM state diagram! Each button press advances MODE_OFF -> MODE_SLOW -> MODE_FAST -> MODE_SOLID. Simulate to inspect symbolic state waveforms.',
        actionLabel: '▶ Simulate 4-Mode LED FSM',
      },
      zh: {
        title: '第 3 章：四模式切换 LED 状态机（state_name / goto）',
        body: '右侧已切换至 FSM 状态转移图！每次按键依次切换 MODE_OFF → MODE_SLOW → MODE_FAST → MODE_SOLID。运行仿真观察状态名与闪烁速度变化。',
        actionLabel: '▶ 仿真四模式 LED 状态机',
      },
    },
  },
  {
    id: 'basics-4-proc',
    highlightIds: ['nsx-editor-host', 'nsx-btn-simulate'],
    autoLoadSampleId: 'led-pattern-seq',
    enterView: { rightView: 'diagram', diagramKind: 'activity', drawerTab: 'sim' },
    action: { kind: 'run-sim', sampleId: 'led-pattern-seq', diagramKind: 'flow', rightViewAfter: 'visual' },
    copy: {
      ja: {
        title: '第4章：ダブルフラッシュ発光シーケンスの自動再生（proc / seq）',
        body: '「点灯 → 消灯 → 再点灯 → 完了ランプ並行点灯 → 自動停止」のステップ列を proc と seq で上から順番に記述しました。実行すると手続き連携図（FLOW）とマルチサイクル波形が表示されます。',
        actionLabel: '▶ 発光シーケンスを波形実行',
      },
      en: {
        title: 'Chapter 4: Double-Flash Beacon Pattern Player (proc / seq)',
        body: 'Models an on-demand double-flash sequence (ON -> OFF -> ON -> parallel DoneFlash -> finish) cleanly with proc and seq. Run Simulate to view FLOW + waveforms!',
        actionLabel: '▶ Simulate Blink Pattern Sequencer',
      },
      zh: {
        title: '第 4 章：双闪发光序列自动播放器（proc / seq）',
        body: '使用 proc 与 seq 按先后顺序描述“亮 → 灭 → 亮 → 并行完成提示 → 自动结束”的多拍序列。点击运行查看 FLOW 图与波形。',
        actionLabel: '▶ 仿真双闪序列播放器',
      },
    },
  },
  {
    id: 'basics-5-conflict',
    highlightIds: ['nsx-btn-verify', 'nsx-panel-verify'],
    autoLoadSampleId: 'led-conflict',
    enterView: { rightView: 'diagram', diagramKind: 'activity', drawerTab: 'verify' },
    action: { kind: 'run-verify', sampleId: 'led-conflict', prove: false, rightViewAfter: 'waveform' },
    copy: {
      ja: {
        title: '第5章：SMT 形式検証 — 自動反転タイマと消灯ボタンの同時発火バグを捕まえる',
        body: 'フロー図を見ると「タイマ満了 if」と「消灯ボタン if」が並列に分かれて両方 led_r := を更新しています。形式検証を実行して4サイクル目の衝突反例波形を見つけ、2つ目の if を else if に直して SAFE にしてみましょう！',
        actionLabel: '▶ Lチカ競合バグを検出して反例波形へ遷移',
      },
      en: {
        title: 'Chapter 5: SMT Verification — Catch Timer Wrap vs. Off Button Conflict',
        body: 'Notice in the ACTIVITY flowchart that the timer wrap if and off_btn if run in parallel lanes both writing led_r :=. Click below to catch the V6001 counterexample waveform!',
        actionLabel: '▶ Catch Conflict & Open Counterexample Wave',
      },
      zh: {
        title: '第 5 章：SMT 形式验证 — 捕获定时翻转与灭灯按钮写冲突',
        body: '在行为流程图中可见定时器 if 与灭灯 if 处于两条并行分支且同时写入 led_r :=。点击下方自动捕获第 4 周期冲突反例波形！',
        actionLabel: '▶ 检测冲突并跳转反例波形',
      },
    },
  },
  {
    id: 'basics-6-queue',
    highlightIds: ['nsx-file-tabs', 'nsx-btn-simulate'],
    autoLoadSampleId: 'led-cmd-queue',
    enterView: { rightView: 'diagram', diagramKind: 'block', drawerTab: 'sim' },
    action: { kind: 'run-sim', sampleId: 'led-cmd-queue', diagramKind: 'block', rightViewAfter: 'visual' },
    copy: {
      ja: {
        title: '第6章：階層設計 — コマンドキュー（FIFO）付きマルチファイル LED コントローラ',
        body: '最終章は複数ファイルを接続した階層設計です！右の BLOCK 図には cmd_q : CmdFifo4 インスタンスが表示されています。連続投入された点灯コマンドが順番に LED へ適用される様子を波形で確認しましょう。',
        actionLabel: '▶ キュー付き LED コントローラを波形実行',
      },
      en: {
        title: 'Chapter 6: Hierarchical Design — Multi-File FIFO-Queued LED Controller',
        body: 'Our final chapter connects a FIFO queue instance (cmd_q : CmdFifo4, shown in the BLOCK view) to buffer burst LED pattern commands across multiple files!',
        actionLabel: '▶ Simulate Queued LED Controller',
      },
      zh: {
        title: '第 6 章：层次化设计 — 带 FIFO 命令队列的多文件 LED 控制器',
        body: '最后一章连接子模块实例 cmd_q : CmdFifo4（见右侧 BLOCK 层次框图），缓冲连续下发的亮灯命令并依次更新 LED！',
        actionLabel: '▶ 仿真带队列的 LED 控制器',
      },
    },
  },
];

export function getStepsForMode(
  mode: TutorialModeId,
): readonly TutorialStepSpec[] {
  if (mode === 'quickstart') return QUICKSTART_TOUR_STEPS;
  if (mode === 'nsx-basics') return NSX_BASICS_HANDSON_STEPS;
  return [];
}
