<!-- SPDX-License-Identifier: Apache-2.0 -->
# 2. 内部声明、存储元件、结构体与层次化

本章介绍 `wire`、`reg`（带/不带复位）、`mem`、`struct`、`func_self`、`param_int` / `param_str` 及子模块层次化设计。

## 内部线网 `wire`

```text
wire flag;
wire bus[8];
```

- 同周期组合信号线。跨块共享的线网放在 `module` 顶部，单块局部临时线网声明在对应 `{ ... }` 块首部。

## 寄存器 `reg`（带复位 / 无复位）

```text
reg counter[8] = 8'd0;   // 复位时初始化为 8'd0
reg pipe_data[8];        // 无初始值（无复位连线，适合数据通路寄存器）
```

- 初始值须为整数常量表达式或位字面量，不能使用位宽强转（`E4010`）。

## 存储器 `mem`

```text
mem ram[256][32];                                  // 深度 256 × 32 位
mem bits[16];                                      // 省略位宽时默认 1 位
mem gain_lut[4][6] = { 6'd1, 6'd2, 6'd4, 6'd8 };   // 带初始值列表的 ROM / LUT
```

- **读**：`gain_lut[idx]` 为同周期组合读，支持字内切片 `gain_lut[idx][3 : 0]`。
- **写**：`gain_lut[idx] := wdata;` 在时钟沿同步写入。使用显式位宽索引 `wire idx[ADDR_W];` 可同时避免 `W5003` 与 `V6004`。
- **现代 NSX 扩展（`bit<W>`、通用数组与类型化 `mem`）**：在 `edition = "1.1"` 下可使用前置类型（`bit<8> wire bus;`、`bit<8> reg cnt = 8'd0;`）、通用数组（`reg arr[N][W] = 0;` / `T reg arr[N] = 0;`）与运行时动态索引 `arr[idx]` / `arr[idx] := val;`（`NSX-8.7`），以及复合元素存储器 `T mem ram[DEPTH];`（`NSX-8.6-003`）。

## 结构体 `struct` 与结构体变量

```text
struct Packet {
    tag[2];
    payload[6];
};

Packet reg cur_pkt = { 2'd0, 6'd0 };   // 按字段顺序花括号初始化（或标量 0）
Packet wire next_pkt;                  // 结构体组合线网
Packet reg queue[4] = 0;               // 结构体寄存器数组（edition = "1.1"，仅标量初值）
```

- `struct` 定义末尾必须带分号 **`};`**（`EBNF-054`），支持整体赋值与 `.field` 成员读写。
- **现代 NSX 一等 `struct` 与命名结构体字面量**：在 `edition = "1.1"` 下，`struct` 成员支持 `bit<W>`、`enum` 与嵌套 `struct`，可直接用作模块端口，并支持命名结构体字面量 `Packet { tag = 2'd1, payload = val }`（缺漏/重复报 `E4001`，类型位宽不符报 `E4033`）。

## 模块内控制端口 `func_self`

```text
wire mix_a[6];
wire mix_b[6];
wire mix_y[6];
func_self mix_fn(mix_a, mix_b): mix_y;

func mix_fn {
    return mix_a + mix_b;
}
```

- 参数与返回值须绑定为本模块声明的平坦 `wire`（`NSX-1.3-019`；现代 NSX 也支持 `Packet wire arg;` 等结构体 `wire` 以及控制端口数组 `func_self f[N](arg): ret;`）。

## 参数（`param_int` / `param_str`）与子模块层次化

```text
declare ScaleCell {
    param_int BIAS = 1;
    input din[6];
    output dout[6];
}

ScaleCell u_default;            // 默认 BIAS = 1
ScaleCell u_scale(BIAS = 2);    // 命名参数覆盖（也支持位置参数 ScaleCell u_scale(2);）
ScaleCell lane[4];              // 实例数组（配合 generate 连线）
```

- 在 现代 NSX 中，模块、结构体、枚举与 `const func` 还支持单态化泛型 `<T, const N = 4, M : Proto>` 以及 `: Proto` 协议继承/结构化适配（`NSX-8.9`）。

## 示例：结构体、存储器、`func_self` 与层次化（`PacketStage`）

<!-- nsx-doc-test: id=ref01 top=PacketStage verify-prove -->
```nsx
// SPDX-License-Identifier: Apache-2.0
struct Packet {
    tag[2];
    payload[6];
};

declare ScaleCell {
    param_int BIAS = 1;
    input din[6];
    output dout[6];
}

module ScaleCell {
    dout = din + 6'(BIAS);
}

declare PacketStage {
    input in_tag[2];
    input in_payload[6];
    input wr_lut;
    input lut_idx[2];
    input lut_wdata[6];
    func_in push(in_tag, in_payload);
    output out_tag[2];
    output out_payload[6];
    output tap_out[6];
}

module PacketStage {
    ScaleCell u_scale(BIAS = 2);
    Packet reg cur_pkt = { 2'd0, 6'd0 };
    reg raw_tap[6];
    mem gain_lut[4][6] = { 6'd1, 6'd2, 6'd4, 6'd8 };
    wire mix_a[6];
    wire mix_b[6];
    wire mix_y[6];
    func_self mix_fn(mix_a, mix_b): mix_y;

    func mix_fn {
        return mix_a + mix_b;
    }

    if (wr_lut) {
        gain_lut[lut_idx] := lut_wdata;
    }

    u_scale.din = in_payload;

    func push {
        Packet wire next_pkt;
        wire lut_val[6];
        lut_val = gain_lut[in_tag];
        next_pkt = { in_tag, mix_fn(u_scale.dout, lut_val) };
        cur_pkt := next_pkt;
        raw_tap := in_payload;
    }

    out_tag = cur_pkt.tag;
    out_payload = cur_pkt.payload;
    tap_out = raw_tap;
}
```

<StudioLink target="ref01" title="Ref 2: PacketStage（struct / reg / mem / func_self / 层次化）" top="PacketStage" autorun="verify" />

### 生成层级框图

```sh
nsx diagram --kind block --format svg --top PacketStage --output packet_stage.svg
```
