<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { useData } from 'vitepress';
import { computed } from 'vue';

const props = withDefaults(
  defineProps<{
    kind?: 'pipeline' | 'soc';
  }>(),
  { kind: 'soc' },
);

const { lang } = useData();

const localeKey = computed<'ja' | 'en' | 'zh'>(() => {
  const tag = (lang.value ?? '').toLowerCase();
  if (tag.startsWith('en')) return 'en';
  if (tag.startsWith('zh')) return 'zh';
  return 'ja';
});

const text = computed(() => {
  if (localeKey.value === 'en') {
    return {
      pipeAria: '5-stage CPU proc relay pipeline diagram',
      pipeTitle: 'CPU Instruction Cycle as an NSX proc Baton Relay',
      stFetch: '1. Fetch',
      stFetchSub: 'Read insn at PC',
      stDecode: '2. Decode',
      stDecodeSub: 'Opcode & imm',
      stReg: '3. RegRead',
      stRegSub: 'Read x0..x31',
      stExec: '4. Execute',
      stExecSub: 'ALU / Branch',
      stWb: '5. WriteBack',
      stWbSub: 'Save rd & next PC',
      pipeLoop: 'Next instruction (pass next PC back to fetch_stage)',
      pipeMulti: 'Multi-cycle path: IntDiv / 3-stage Mul / Sv32 MMU',
      socAria: 'ChibiVSoc architecture diagram',
      socBox: 'ChibiVSoc (src/soc.nsx)',
      coreTitle: 'Rv32Core (src/cpu.nsx)',
      coreSub: 'proc Pipeline + Sv32 MMU',
      divTitle: 'IntDiv (src/div32.nsx)',
      divSub: 'M-Extension Divider',
      busTitle: 'Control-Port Bus',
      busSub: 'func cpu.bus_read / bus_write',
      uartSub: 'Serial Console (0x1000_0000)',
      clintSub: '64-bit Timer & IRQ (0x1100_0000)',
      sysconSub: 'Poweroff / Reboot (0x1110_0000)',
      ramTitle: 'External RAM (64 MiB)',
      ramSub1: '0x8000_0000 - 0x83FF_FFFF',
      ramSub2: 'Verilator C++ RAM / FPGA: SDRAM or DDR',
      irqLabel: 'irq_timer / irq_soft / mtime',
    };
  }
  if (localeKey.value === 'zh') {
    return {
      pipeAria: '5 阶段 CPU proc 接力流水线示意图',
      pipeTitle: '用 NSX proc 接力表达的 CPU 指令执行循环',
      stFetch: '1. 取指 Fetch',
      stFetchSub: '按 PC 读取指令',
      stDecode: '2. 译码 Decode',
      stDecodeSub: '解析操作码与立即数',
      stReg: '3. 读寄存器',
      stRegSub: '读取 x0..x31',
      stExec: '4. 执行 Execute',
      stExecSub: 'ALU 运算与分支',
      stWb: '5. 写回 WriteBack',
      stWbSub: '写回 rd 与下一 PC',
      pipeLoop: '下一条指令（将下一 PC 交回 fetch_stage）',
      pipeMulti: '多周期分支：IntDiv 除法 / 三级乘法 / Sv32 MMU',
      socAria: 'ChibiVSoc 架构框图',
      socBox: 'ChibiVSoc (src/soc.nsx)',
      coreTitle: 'Rv32Core (src/cpu.nsx)',
      coreSub: 'proc 流水线 + Sv32 MMU',
      divTitle: 'IntDiv (src/div32.nsx)',
      divSub: 'M 扩展除法器',
      busTitle: '控制端口总线',
      busSub: 'func cpu.bus_read / bus_write',
      uartSub: '串口控制台 (0x1000_0000)',
      clintSub: '64 位定时器与中断 (0x1100_0000)',
      sysconSub: '关机 / 重启控制 (0x1110_0000)',
      ramTitle: '外部 RAM (64 MiB)',
      ramSub1: '0x8000_0000 - 0x83FF_FFFF',
      ramSub2: 'Verilator 内存模型 / FPGA 需外接 SDRAM/DDR',
      irqLabel: 'irq_timer / irq_soft / mtime',
    };
  }
  return {
    pipeAria: '5段 CPU proc リレーパイプライン図',
    pipeTitle: 'NSX の proc リレーで表す CPU の 5 ステップ動作',
    stFetch: '1. 命令取出し',
    stFetchSub: 'fetch_stage (PC)',
    stDecode: '2. 命令解読',
    stDecodeSub: 'decode_stage',
    stReg: '3. レジスタ読出し',
    stRegSub: 'reg_stage (x0..x31)',
    stExec: '4. 計算・分岐',
    stExecSub: 'exec_stage (ALU)',
    stWb: '5. 結果書戻し',
    stWbSub: 'wb_stage (rd / PC)',
    pipeLoop: '次の命令へ（次 PC を fetch_stage へバトンタッチ）',
    pipeMulti: '多サイクル処理への分岐：IntDiv 除算 / 3段乗算 / Sv32 MMU',
    socAria: 'ChibiVSoc 全体構成図',
    socBox: 'ChibiVSoc (src/soc.nsx)',
    coreTitle: 'Rv32Core (src/cpu.nsx)',
    coreSub: 'proc パイプライン + Sv32 MMU',
    divTitle: 'IntDiv (src/div32.nsx)',
    divSub: 'M 拡張 除算器',
    busTitle: '制御端子バス',
    busSub: 'func cpu.bus_read / bus_write',
    uartSub: 'シリアル入出力 (0x1000_0000)',
    clintSub: '64bit タイマ・割込み (0x1100_0000)',
    sysconSub: '終了・再起動 (0x1110_0000)',
    ramTitle: '外部 RAM (64 MiB)',
    ramSub1: '0x8000_0000 - 0x83FF_FFFF',
    ramSub2: 'Verilator RAM / 実機 FPGA は SDRAM 等が必要',
    irqLabel: 'irq_timer / irq_soft / mtime',
  };
});
</script>

<template>
  <figure class="nsx-diagram-frame">
    <svg
      v-if="props.kind === 'pipeline'"
      viewBox="0 0 820 205"
      role="img"
      :aria-label="text.pipeAria"
      class="nsx-diagram-svg"
    >
      <defs>
        <marker
          id="nsx-arrow-pipe"
          viewBox="0 0 10 10"
          refX="8.5"
          refY="5"
          markerWidth="7"
          markerHeight="7"
          orient="auto-start-reverse"
        >
          <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="var(--vp-c-brand-1)" />
        </marker>
      </defs>

      <text x="410" y="22" text-anchor="middle" class="nsx-svg-heading">
        {{ text.pipeTitle }}
      </text>

      <!-- 5 proc stages -->
      <rect x="16" y="42" width="136" height="60" rx="10" class="nsx-svg-box-accent" />
      <text x="84" y="67" text-anchor="middle" class="nsx-svg-label">{{ text.stFetch }}</text>
      <text x="84" y="87" text-anchor="middle" class="nsx-svg-sub">{{ text.stFetchSub }}</text>

      <line x1="152" y1="72" x2="177" y2="72" class="nsx-svg-edge" marker-end="url(#nsx-arrow-pipe)" />

      <rect x="180" y="42" width="136" height="60" rx="10" class="nsx-svg-box" />
      <text x="248" y="67" text-anchor="middle" class="nsx-svg-label">{{ text.stDecode }}</text>
      <text x="248" y="87" text-anchor="middle" class="nsx-svg-sub">{{ text.stDecodeSub }}</text>

      <line x1="316" y1="72" x2="341" y2="72" class="nsx-svg-edge" marker-end="url(#nsx-arrow-pipe)" />

      <rect x="344" y="42" width="136" height="60" rx="10" class="nsx-svg-box" />
      <text x="412" y="67" text-anchor="middle" class="nsx-svg-label">{{ text.stReg }}</text>
      <text x="412" y="87" text-anchor="middle" class="nsx-svg-sub">{{ text.stRegSub }}</text>

      <line x1="480" y1="72" x2="505" y2="72" class="nsx-svg-edge" marker-end="url(#nsx-arrow-pipe)" />

      <rect x="508" y="42" width="136" height="60" rx="10" class="nsx-svg-box-accent" />
      <text x="576" y="67" text-anchor="middle" class="nsx-svg-label">{{ text.stExec }}</text>
      <text x="576" y="87" text-anchor="middle" class="nsx-svg-sub">{{ text.stExecSub }}</text>

      <line x1="644" y1="72" x2="669" y2="72" class="nsx-svg-edge" marker-end="url(#nsx-arrow-pipe)" />

      <rect x="672" y="42" width="132" height="60" rx="10" class="nsx-svg-box" />
      <text x="738" y="67" text-anchor="middle" class="nsx-svg-label">{{ text.stWb }}</text>
      <text x="738" y="87" text-anchor="middle" class="nsx-svg-sub">{{ text.stWbSub }}</text>

      <!-- Multi-cycle branch under exec_stage -->
      <path d="M 576 102 L 576 125" class="nsx-svg-edge-dashed" marker-end="url(#nsx-arrow-pipe)" />
      <rect x="424" y="128" width="290" height="32" rx="8" class="nsx-svg-box-muted" />
      <text x="569" y="149" text-anchor="middle" class="nsx-svg-sub">{{ text.pipeMulti }}</text>

      <!-- Loop back from wb_stage to fetch_stage -->
      <path
        d="M 738 102 L 738 176 L 84 176 L 84 106"
        fill="none"
        class="nsx-svg-edge"
        marker-end="url(#nsx-arrow-pipe)"
      />
      <text x="410" y="194" text-anchor="middle" class="nsx-svg-sub">{{ text.pipeLoop }}</text>
    </svg>

    <svg
      v-else
      viewBox="0 0 820 310"
      role="img"
      :aria-label="text.socAria"
      class="nsx-diagram-svg"
    >
      <defs>
        <marker
          id="nsx-arrow-soc"
          viewBox="0 0 10 10"
          refX="8.5"
          refY="5"
          markerWidth="7"
          markerHeight="7"
          orient="auto-start-reverse"
        >
          <path d="M 0 1.5 L 9 5 L 0 8.5 z" fill="var(--vp-c-brand-1)" />
        </marker>
      </defs>

      <!-- SoC container -->
      <rect x="12" y="12" width="548" height="286" rx="14" class="nsx-svg-group" />
      <text x="28" y="34" class="nsx-svg-heading">{{ text.socBox }}</text>

      <!-- CPU Core -->
      <rect x="30" y="54" width="184" height="72" rx="10" class="nsx-svg-box-accent" />
      <text x="122" y="84" text-anchor="middle" class="nsx-svg-label">{{ text.coreTitle }}</text>
      <text x="122" y="106" text-anchor="middle" class="nsx-svg-sub">{{ text.coreSub }}</text>

      <!-- Divider -->
      <rect x="30" y="182" width="184" height="62" rx="10" class="nsx-svg-box" />
      <text x="122" y="209" text-anchor="middle" class="nsx-svg-label">{{ text.divTitle }}</text>
      <text x="122" y="229" text-anchor="middle" class="nsx-svg-sub">{{ text.divSub }}</text>

      <!-- Core <-> IntDiv -->
      <line
        x1="122"
        y1="126"
        x2="122"
        y2="178"
        class="nsx-svg-edge"
        marker-start="url(#nsx-arrow-soc)"
        marker-end="url(#nsx-arrow-soc)"
      />

      <!-- Bus fabric -->
      <rect x="242" y="54" width="124" height="190" rx="10" class="nsx-svg-box" />
      <text x="304" y="142" text-anchor="middle" class="nsx-svg-label">{{ text.busTitle }}</text>
      <text x="304" y="162" text-anchor="middle" class="nsx-svg-sub">bus_read</text>
      <text x="304" y="178" text-anchor="middle" class="nsx-svg-sub">bus_write</text>

      <!-- Core <-> Bus -->
      <line
        x1="214"
        y1="90"
        x2="239"
        y2="90"
        class="nsx-svg-edge"
        marker-end="url(#nsx-arrow-soc)"
      />

      <!-- Peripherals inside SoC -->
      <rect x="394" y="54" width="150" height="54" rx="10" class="nsx-svg-box" />
      <text x="469" y="76" text-anchor="middle" class="nsx-svg-label">Uart8250</text>
      <text x="469" y="95" text-anchor="middle" class="nsx-svg-sub">{{ text.uartSub }}</text>

      <rect x="394" y="122" width="150" height="54" rx="10" class="nsx-svg-box" />
      <text x="469" y="144" text-anchor="middle" class="nsx-svg-label">Clint</text>
      <text x="469" y="163" text-anchor="middle" class="nsx-svg-sub">{{ text.clintSub }}</text>

      <rect x="394" y="190" width="150" height="54" rx="10" class="nsx-svg-box" />
      <text x="469" y="212" text-anchor="middle" class="nsx-svg-label">syscon</text>
      <text x="469" y="231" text-anchor="middle" class="nsx-svg-sub">{{ text.sysconSub }}</text>

      <!-- Bus -> Peripherals -->
      <line x1="366" y1="81" x2="391" y2="81" class="nsx-svg-edge" marker-end="url(#nsx-arrow-soc)" />
      <line x1="366" y1="149" x2="391" y2="149" class="nsx-svg-edge" marker-end="url(#nsx-arrow-soc)" />
      <line x1="366" y1="217" x2="391" y2="217" class="nsx-svg-edge" marker-end="url(#nsx-arrow-soc)" />

      <!-- Clint -> Core IRQ feedback -->
      <path
        d="M 469 176 L 469 272 L 170 272 L 170 130"
        fill="none"
        class="nsx-svg-edge-dashed"
        marker-end="url(#nsx-arrow-soc)"
      />
      <text x="322" y="288" text-anchor="middle" class="nsx-svg-sub">{{ text.irqLabel }}</text>

      <!-- External RAM box -->
      <rect x="594" y="96" width="214" height="106" rx="12" class="nsx-svg-box-ext" />
      <text x="701" y="128" text-anchor="middle" class="nsx-svg-label">{{ text.ramTitle }}</text>
      <text x="701" y="150" text-anchor="middle" class="nsx-svg-sub">{{ text.ramSub1 }}</text>
      <text x="701" y="176" text-anchor="middle" class="nsx-svg-sub-small">{{ text.ramSub2 }}</text>

      <!-- Bus <-> External RAM -->
      <path
        d="M 366 112 L 560 112 L 560 149 L 590 149"
        fill="none"
        class="nsx-svg-edge"
        marker-end="url(#nsx-arrow-soc)"
      />
    </svg>
  </figure>
</template>

<style scoped>
.nsx-diagram-frame {
  margin: 18px 0 22px;
  padding: 12px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 12px;
  background: var(--vp-c-bg-soft);
  overflow-x: auto;
}

.nsx-diagram-svg {
  display: block;
  width: 100%;
  max-width: 820px;
  height: auto;
  margin: 0 auto;
}

.nsx-svg-group {
  fill: var(--vp-c-bg);
  stroke: var(--vp-c-divider);
  stroke-width: 1.5;
}

.nsx-svg-box {
  fill: var(--vp-c-bg-soft);
  stroke: var(--vp-c-divider);
  stroke-width: 1.5;
}

.nsx-svg-box-accent {
  fill: var(--vp-c-brand-soft);
  stroke: var(--vp-c-brand-1);
  stroke-width: 1.75;
}

.nsx-svg-box-muted {
  fill: var(--vp-c-default-soft);
  stroke: var(--vp-c-divider);
  stroke-dasharray: 4 3;
  stroke-width: 1.25;
}

.nsx-svg-box-ext {
  fill: var(--vp-c-bg);
  stroke: var(--vp-c-brand-1);
  stroke-dasharray: 5 4;
  stroke-width: 1.75;
}

.nsx-svg-edge {
  stroke: var(--vp-c-brand-1);
  stroke-width: 1.75;
}

.nsx-svg-edge-dashed {
  stroke: var(--vp-c-brand-1);
  stroke-dasharray: 5 4;
  stroke-width: 1.4;
}

.nsx-svg-heading {
  fill: var(--vp-c-text-1);
  font-size: 13px;
  font-weight: 700;
  font-family: var(--vp-font-family-base);
}

.nsx-svg-label {
  fill: var(--vp-c-text-1);
  font-size: 12.5px;
  font-weight: 700;
  font-family: var(--vp-font-family-base);
}

.nsx-svg-sub {
  fill: var(--vp-c-text-2);
  font-size: 10.5px;
  font-family: var(--vp-font-family-mono);
}

.nsx-svg-sub-small {
  fill: var(--vp-c-text-2);
  font-size: 9.5px;
  font-family: var(--vp-font-family-base);
}
</style>
