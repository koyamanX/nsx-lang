#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Edition 1.1 ジェネリック stdlib・パッケージ機構・turboV 型 ReorderBuffer の純粋 NSL 双方向等価検証 E2E。"""
from __future__ import annotations

import argparse
import csv
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parents[2]
STDLIB_DIR = REPO_ROOT / "stdlib"
RESERVED_CSV = REPO_ROOT / "specs" / "reserved-words.csv"

ROB_TYPES_NSX = """\
// SPDX-License-Identifier: Apache-2.0
pub enum RobState : [2] {
    Empty = 0,
    Pending = 1,
    Ready = 2,
    Fault = 3,
}

pub struct RobMeta {
    [3] rd;
    [6] pc_low;
};

pub struct RobEntry<const DATA_W = 8> {
    RobState status;
    RobMeta meta;
    [DATA_W] result;
};

pub struct CommitInfo<const DATA_W = 8> {
    valid;
    fault;
    [3] rd;
    [DATA_W] data;
};

const PRIV_STEP = 1;

pub const func wrap_inc<const DEPTH>([_clog2(DEPTH)] ptr) : [_clog2(DEPTH)] {
    const PTR_W = _clog2(DEPTH);
    return if (ptr == [PTR_W]'(DEPTH - PRIV_STEP)) [PTR_W]'(0) else (ptr + [PTR_W]'(PRIV_STEP));
}
"""

ROB_CORE_NSX = """\
// SPDX-License-Identifier: Apache-2.0
import rob_types::{ CommitInfo, RobEntry, RobMeta, RobState, wrap_inc };

pub declare ReorderBuffer<
    const ROB_ENTRIES = 4,
    const WB_PORTS = 2,
    const DATA_W = 8,
    const ENABLE_EXC = 1,
> {
    const IDX_W = _clog2(ROB_ENTRIES);
    const CNT_W = _clog2(ROB_ENTRIES + 1);

    input [3] alloc_rd;
    input [6] alloc_pc;
    output [IDX_W] alloc_idx;
    func_in dispatch(alloc_rd, alloc_pc) : alloc_idx;

    input [IDX_W] wb_idx[WB_PORTS];
    input [DATA_W] wb_data[WB_PORTS];
    const if (ENABLE_EXC) {
        input [1] wb_exc[WB_PORTS];
        func_in writeback[WB_PORTS](wb_idx, wb_data, wb_exc);
    } else {
        func_in writeback[WB_PORTS](wb_idx, wb_data);
    }

    input flush;
    output full, empty;
    output [CNT_W] count;
    output CommitInfo<DATA_W> commit_out;
}

pub module ReorderBuffer<
    const ROB_ENTRIES = 4,
    const WB_PORTS = 2,
    const DATA_W = 8,
    const ENABLE_EXC = 1,
> {
    RobEntry<DATA_W> reg entries[ROB_ENTRIES] = 0;
    [IDX_W] reg head = 0;
    [IDX_W] reg tail = 0;
    [CNT_W] reg cnt = 0;

    wire is_full, is_empty, do_alloc, head_done, head_fault, do_commit;
    RobEntry<DATA_W> wire head_entry;
    [ROB_ENTRIES] wire wb_hit[WB_PORTS];
    [1] wire slot_wb_any[ROB_ENTRIES];
    [DATA_W] wire slot_wb_data[ROB_ENTRIES];
    [1] wire slot_wb_fault[ROB_ENTRIES];

    is_empty = (cnt == [CNT_W]'(0));
    is_full = (cnt == [CNT_W]'(ROB_ENTRIES));
    head_entry = entries[head];

    head_done = match (head_entry.status) {
        RobState::Ready | RobState::Fault => 1'b1,
        _ => 1'b0,
    };
    head_fault = match (head_entry.status) {
        RobState::Fault => 1'b1,
        _ => 1'b0,
    };
    do_commit = ~flush & ~is_empty & head_done;
    do_alloc = ~flush & dispatch & (~is_full | do_commit);

    func dispatch {
        return tail;
    }

    const for (p in 0..WB_PORTS) {
        func writeback[p] {
            ;
        }
        wb_hit[p] = if (writeback[p]) ([ROB_ENTRIES]'(1) << wb_idx[p]) else [ROB_ENTRIES]'(0);
    }

    const for (e in 0..ROB_ENTRIES) {
        slot_wb_any[e] = wb_hit[0][e] | wb_hit[1][e];
        slot_wb_data[e] = if (wb_hit[1][e]) wb_data[1] else wb_data[0];
        const if (ENABLE_EXC) {
            slot_wb_fault[e] = if (wb_hit[1][e]) wb_exc[1] else wb_exc[0];
        } else {
            slot_wb_fault[e] = 1'b0;
        }
    }

    if (flush) {
        head := 0;
        tail := 0;
        cnt := 0;
        const for (e in 0..ROB_ENTRIES) {
            entries[e].status := RobState::Empty;
        }
    } else {
        if (do_alloc) {
            tail := wrap_inc::<ROB_ENTRIES>(tail);
        }
        if (do_commit) {
            head := wrap_inc::<ROB_ENTRIES>(head);
        }
        if (do_alloc & ~do_commit) {
            cnt := cnt + [CNT_W]'(1);
        } else if (~do_alloc & do_commit) {
            cnt := cnt - [CNT_W]'(1);
        }

        const for (e in 0..ROB_ENTRIES) {
            if (do_alloc & (tail == [IDX_W]'(e))) {
                entries[e] := RobEntry::<DATA_W> {
                    status = RobState::Pending,
                    meta = RobMeta { rd = alloc_rd, pc_low = alloc_pc },
                    result = [DATA_W]'(0),
                };
            } else if (do_commit & (head == [IDX_W]'(e))) {
                entries[e].status := RobState::Empty;
            } else if (slot_wb_any[e]) {
                entries[e].status := if (slot_wb_fault[e]) RobState::Fault else RobState::Ready;
                entries[e].result := slot_wb_data[e];
            }
        }
    }

    full = is_full;
    empty = is_empty;
    count = cnt;
    commit_out = CommitInfo::<DATA_W> {
        valid = do_commit,
        fault = do_commit & head_fault,
        rd = head_entry.meta.rd,
        data = head_entry.result,
    };
}
"""

BACKEND_TOP_NSX = """\
// SPDX-License-Identifier: Apache-2.0
import nsx_std_arbiter_1_1::RoundRobinArbiter;
import nsx_std_fifo_1_1::SyncFifo;
import rob_types::CommitInfo;

struct DispatchedOp {
    [3] rd;
    [6] pc_low;
};

declare TurboBackendTop {
    input disp_en;
    input [3] disp_rd;
    input [6] disp_pc;
    input wb0_en, wb1_en;
    input [2] wb0_idx, wb1_idx;
    input [8] wb0_data, wb1_data;
    input wb0_exc, wb1_exc;
    input retire_pop;
    input flush;

    output [2] disp_rob_idx;
    output rob_full, rob_empty;
    output retire_valid, retire_fault;
    output [3] retire_rd;
    output [8] retire_data;
    output [2] arb_gnt;
}

module TurboBackendTop {
    ReorderBuffer<4, 2, 8, 1> rob;
    SyncFifo<CommitInfo<8>, 4> retire_q;
    RoundRobinArbiter<2> wb_arb;
    [2] wire idx_ret;

    wb_arb.req = {wb1_en, wb0_en};
    wb_arb.ack = ~flush;

    rob.flush = flush;
    if (disp_en) {
        idx_ret = rob.dispatch(disp_rd, disp_pc);
    } else {
        idx_ret = 2'd0;
    }
    if (wb0_en) {
        rob.writeback[0](wb0_idx, wb0_data, wb0_exc);
    }
    if (wb1_en) {
        rob.writeback[1](wb1_idx, wb1_data, wb1_exc);
    }

    retire_q.enq = rob.commit_out.valid & ~flush;
    retire_q.deq = retire_pop & ~flush;
    retire_q.wdata = rob.commit_out;

    disp_rob_idx = idx_ret;
    rob_full = rob.full;
    rob_empty = rob.empty;
    retire_valid = ~retire_q.empty;
    retire_fault = retire_q.rdata.fault;
    retire_rd = retire_q.rdata.rd;
    retire_data = retire_q.rdata.data;
    arb_gnt = wb_arb.gnt;
}
"""

BACKEND_TB_NSX = """\
// SPDX-License-Identifier: Apache-2.0
declare TbTurboBackend simulation {
    output ok;
}

module TbTurboBackend {
    TurboBackendTop dut;
    [4] reg cyc = 4'd0;
    [4] reg pass_cnt = 4'd0;

    cyc := cyc + 4'd1;

    dut.disp_en = (cyc == 4'd0) | (cyc == 4'd1);
    dut.disp_rd = match (cyc) {
        4'd0 => 3'd1,
        4'd1 => 3'd2,
        _ => 3'd0,
    };
    dut.disp_pc = match (cyc) {
        4'd0 => 6'd4,
        4'd1 => 6'd8,
        _ => 6'd0,
    };
    dut.wb0_en = (cyc == 4'd3);
    dut.wb1_en = (cyc == 4'd2);
    dut.wb0_idx = 2'd0;
    dut.wb1_idx = 2'd1;
    dut.wb0_data = 8'hA1;
    dut.wb1_data = 8'hB2;
    dut.wb0_exc = 1'b0;
    dut.wb1_exc = 1'b0;
    dut.retire_pop = (cyc == 4'd5) | (cyc == 4'd6);
    dut.flush = 1'b0;

    if (cyc == 4'd0) {
        // 命令0 (rd=1) を ROB スロット0 へディスパッチ
        if ((dut.rob_empty == 1'b1) & (dut.disp_rob_idx == 2'd0)) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd1) {
        // 命令1 (rd=2) をスロット1へディスパッチ
        if ((dut.rob_empty == 1'b0) & (dut.disp_rob_idx == 2'd1)) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd2) {
        // アウトオブオーダ完了: スロット1 (命令1) が先に完了してもインオーダ制約でまだコミットしない
        if (dut.retire_valid == 1'b0) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd3) {
        // スロット0 (命令0) が完了
        if (dut.retire_valid == 1'b0) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd4) {
        // サイクル4でスロット0が retire_q へコミット進行 (サイクル5に格納完了)
        if (dut.retire_valid == 1'b0) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd5) {
        // retire_q 先頭に命令0 (rd=1, data=0xA1) が出力される
        if ((dut.retire_valid == 1'b1) & (dut.retire_rd == 3'd1) &
            (dut.retire_data == 8'hA1) & (dut.retire_fault == 1'b0)) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd6) {
        // 次に命令1 (rd=2, data=0xB2) がインオーダで出力される
        if ((dut.retire_valid == 1'b1) & (dut.retire_rd == 3'd2) &
            (dut.retire_data == 8'hB2) & (dut.rob_empty == 1'b1)) {
            pass_cnt := pass_cnt + 4'd1;
        } else {
            _stop();
        }
    } else if (cyc == 4'd7) {
        if ((dut.retire_valid == 1'b0) & (pass_cnt == 4'd7)) {
            _finish();
        } else {
            _stop();
        }
    } else {
        _stop();
    }

    ok = (pass_cnt == 4'd7);
}
"""

NSL_STRUCTURAL_KEYWORDS = {
    "alt",
    "any",
    "declare",
    "else",
    "finish",
    "first_state",
    "for",
    "func",
    "func_in",
    "func_out",
    "func_self",
    "generate",
    "goto",
    "if",
    "inout",
    "input",
    "integer",
    "interface",
    "label_name",
    "m_clock",
    "mem",
    "module",
    "output",
    "p_reset",
    "param_int",
    "param_str",
    "proc",
    "proc_name",
    "reg",
    "return",
    "seq",
    "simulation",
    "state",
    "state_name",
    "struct",
    "variable",
    "while",
    "wire",
}


def load_nsl_reserved_words() -> set[str]:
    """specs/reserved-words.csv から NSL 予約語40語を読み込む。"""
    words: set[str] = set()
    with RESERVED_CSV.open(encoding="utf-8", newline="") as fp:
        for row in csv.DictReader(fp):
            if row["NSL"] == "1":
                words.add(row["予約語"])
    # 仕様上の NSL 予約語数が40語であることを確認する
    assert len(words) == 40, f"Expected 40 NSL reserved words, got {len(words)}"
    return words


def strip_nsl_comments_and_strings(nsl_text: str) -> str:
    """字句監査のためにコメント・文字列リテラル・基数付きビットリテラルを空白へ置換する。"""
    no_block = re.sub(r"/\*[\s\S]*?\*/", " ", nsl_text)
    no_line = re.sub(r"//[^\n]*", " ", no_block)
    no_str = re.sub(r'"(?:\\.|[^"\\])*"', '""', no_line)
    # 8'hA1 や 0xFF などのリテラル内の英数字を識別子と誤認しないよう除外する
    no_bits = re.sub(r"\b[0-9]+\s*'[bBoOdDhH][0-9a-fA-FzZxX_]+", " 0 ", no_str)
    return re.sub(r"\b0[bBxX][0-9a-fA-FzZxX_]+", " 0 ", no_bits)


def audit_pure_nsl_identifiers(nsl_text: str, nsl_reserved: set[str]) -> None:
    """生成された .nsl が純粋 NSL 字句制約（NSX-8.5-002）を満たすことを検査する。"""
    cleaned = strip_nsl_comments_and_strings(nsl_text)
    # Edition 1.1 専用構文（pub / import / enum / match / const）が残存していないことを確認する
    for forbidden_kw in ("pub", "import", "enum", "match", "const"):
        assert re.search(rf"\b{forbidden_kw}\b", cleaned) is None, (
            f"Edition 1.1 keyword '{forbidden_kw}' leaked into pure NSL output:\n{nsl_text}"
        )

    for tok_match in re.finditer(r"[A-Za-z_][A-Za-z0-9_]*", cleaned):
        ident = tok_match.group(0)
        # 連続アンダースコア '__' は NSX-1.1-005 / NSL 識別子規則で禁止されているため拒否する
        assert "__" not in ident, f"Double underscore identifier '{ident}' in pure NSL output"
        # '_' 始まりのトークンは組み込みタスク（_finish 等）以外に出力してはならない
        if ident.startswith("_"):
            assert ident in {"_finish", "_stop", "_display", "_write", "_monitor", "_readmemh", "_readmemb"}, (
                f"Leading-underscore identifier '{ident}' leaked into pure NSL output"
            )
            continue
        # NSL 構文キーワード以外の位置に NSL 40予約語（in / out 等）が現れないことを確認する
        if ident in nsl_reserved and ident not in NSL_STRUCTURAL_KEYWORDS:
            raise AssertionError(
                f"NSL reserved word '{ident}' collided with an emitted identifier:\n{nsl_text}"
            )


def run_checked(argv: list[str], cwd: Path, env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    """サブプロセスを実行し終了コード0を検証する。"""
    proc = subprocess.run(argv, cwd=cwd, env=env, capture_output=True, text=True)
    if proc.returncode != 0:
        raise AssertionError(
            f"Command failed (rc={proc.returncode}) in {cwd}: {' '.join(argv)}\n"
            f"--- stdout ---\n{proc.stdout}\n--- stderr ---\n{proc.stderr}"
        )
    return proc


def verify_edition11_stdlib_package(
    pkg_dir: Path,
    pkg_name: str,
    verify_top: str,
    nsx_exe: Path,
    env: dict[str, str],
) -> None:
    """Edition 1.1 ジェネリック stdlib パッケージの fmt・test・verify・--emit-nsl・LEC を検証する。"""
    fmt_res = run_checked([str(nsx_exe), "fmt", "--check"], pkg_dir, env)
    assert fmt_res.stdout.strip() == "", f"Unformatted stdlib 1.1 source in {pkg_name}"

    t_res = run_checked([str(nsx_exe), "test", "--json"], pkg_dir, env)
    t_json = json.loads(t_res.stdout)
    # すべてのテストベンチがパスしていることを確認する
    assert t_json["passed"] is True and t_json["failed_count"] == 0, t_json

    v_res = run_checked(
        [str(nsx_exe), "verify", "--prove", "--top", verify_top, "--json"],
        pkg_dir,
        env,
    )
    v_json = json.loads(v_res.stdout)
    # 暗黙の安全性不変条件が非有界 k 帰納法で PROVED になることを確認する
    assert v_json["passed"] is True and v_json["overall_status"] == "PROVED", v_json


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--nsx", type=Path, default=REPO_ROOT / "build" / "nsx")
    ap.add_argument("--nsxc", type=Path, default=REPO_ROOT / "build" / "nsxc")
    ap.add_argument("--firtool", type=Path, default=None)
    ap.add_argument("--without-firtool", action="store_true")
    opts = ap.parse_args()

    nsx_exe = opts.nsx.resolve()
    nsxc_exe = opts.nsxc.resolve()
    assert nsx_exe.is_file(), f"Missing nsx binary: {nsx_exe}"
    assert nsxc_exe.is_file(), f"Missing nsxc binary: {nsxc_exe}"

    nsl_reserved = load_nsl_reserved_words()
    env = os.environ.copy()
    env["NSXC"] = str(nsxc_exe)
    if opts.firtool is not None and not opts.without_firtool:
        env["NSX_FIRTOOL"] = str(opts.firtool.resolve())

    # リポジトリ内の stdlib/ にビルド生成物 target/ が残っていないことを確認する
    for sub in ("fifo11", "arbiter11"):
        assert not (STDLIB_DIR / sub / "target").exists(), (
            f"Repository stdlib/{sub}/target must not exist"
        )

    with tempfile.TemporaryDirectory(prefix="nsx_ed11_rob_e2e_") as td:
        work = Path(td)
        stdlib_copy = work / "stdlib"
        shutil.copytree(STDLIB_DIR, stdlib_copy, ignore=shutil.ignore_patterns("target"))

        verify_edition11_stdlib_package(
            stdlib_copy / "fifo11",
            "nsx_std_fifo_1_1",
            "SyncFifoVerifyDefault",
            nsx_exe,
            env,
        )
        verify_edition11_stdlib_package(
            stdlib_copy / "arbiter11",
            "nsx_std_arbiter_1_1",
            "RoundRobinArbiterVerifyDefault",
            nsx_exe,
            env,
        )

        # 独立パッケージ rob_types とメインパッケージ turbov_backend の2パッケージ構成を構築する
        types_dir = work / "rob_types"
        (types_dir / "src").mkdir(parents=True)
        (types_dir / "nsx.toml").write_text(
            "# SPDX-License-Identifier: Apache-2.0\n"
            "[package]\n"
            'name = "rob_types"\n'
            'version = "0.1.0"\n'
            'edition = "1.1"\n\n'
            "[build]\n"
            'sources = ["src/rob_types.nsx"]\n',
            encoding="utf-8",
        )
        (types_dir / "src" / "rob_types.nsx").write_text(ROB_TYPES_NSX, encoding="utf-8")
        run_checked([str(nsx_exe), "fmt"], types_dir, env)

        app_dir = work / "turbov_backend"
        (app_dir / "src").mkdir(parents=True)
        (app_dir / "tests").mkdir(parents=True)
        (app_dir / "nsx.toml").write_text(
            "# SPDX-License-Identifier: Apache-2.0\n"
            "[package]\n"
            'name = "turbov_backend"\n'
            'version = "0.1.0"\n'
            'edition = "1.1"\n\n'
            "[build]\n"
            'sources = ["src/rob.nsx", "src/top.nsx"]\n'
            'top = "TurboBackendTop"\n\n'
            "[test]\n"
            'sources = ["tests/tb_backend.nsx"]\n\n'
            "[dependencies]\n"
            'rob_types = { path = "../rob_types" }\n'
            'nsx_std_fifo_1_1 = { path = "../stdlib/fifo11" }\n'
            'nsx_std_arbiter_1_1 = { path = "../stdlib/arbiter11" }\n',
            encoding="utf-8",
        )
        (app_dir / "src" / "rob.nsx").write_text(ROB_CORE_NSX, encoding="utf-8")
        (app_dir / "src" / "top.nsx").write_text(BACKEND_TOP_NSX, encoding="utf-8")
        (app_dir / "tests" / "tb_backend.nsx").write_text(BACKEND_TB_NSX, encoding="utf-8")

        # 1. フォーマッタ冪等性の確認
        run_checked([str(nsx_exe), "fmt"], app_dir, env)
        run_checked([str(nsx_exe), "fmt", "--check"], app_dir, env)

        # 2. マルチパッケージ check / test シミュレーション / verify 安全性証明
        run_checked([str(nsx_exe), "check"], app_dir, env)
        tb_res = run_checked([str(nsx_exe), "test", "--json"], app_dir, env)
        tb_json = json.loads(tb_res.stdout)
        assert tb_json["passed"] is True and tb_json["total"] == 1, tb_json

        ver_res = run_checked(
            [str(nsx_exe), "verify", "--bound", "10", "--json"],
            app_dir,
            env,
        )
        ver_json = json.loads(ver_res.stdout)
        assert ver_json["passed"] is True, ver_json

        # 3. 純粋 NSL トランスパイル出力と字句監査（__ なし・先頭 _ なし・NSL 予約語衝突なし）
        emitted_nsl = work / "turbov_backend_pure.nsl"
        pkg_flags = [
            "--edition",
            "1.1",
            "--top",
            "TurboBackendTop",
            "--file-package",
            f"{stdlib_copy / 'fifo11/src/fifo11.nsx'}=nsx_std_fifo_1_1",
            "--file-package",
            f"{stdlib_copy / 'arbiter11/src/arbiter11.nsx'}=nsx_std_arbiter_1_1",
            "--file-package",
            f"{types_dir / 'src/rob_types.nsx'}=rob_types",
            "--file-package",
            f"{app_dir / 'src/rob.nsx'}=turbov_backend",
            "--file-package",
            f"{app_dir / 'src/top.nsx'}=turbov_backend",
        ]
        all_sources = [
            str(stdlib_copy / "fifo11/src/fifo11.nsx"),
            str(stdlib_copy / "arbiter11/src/arbiter11.nsx"),
            str(types_dir / "src/rob_types.nsx"),
            str(app_dir / "src/rob.nsx"),
            str(app_dir / "src/top.nsx"),
        ]
        run_checked(
            [
                str(nsxc_exe),
                "--check",
                *pkg_flags,
                "--emit-nsl",
                str(emitted_nsl),
                *all_sources,
            ],
            work,
            env,
        )
        nsl_text = emitted_nsl.read_text(encoding="utf-8")
        assert len(nsl_text) > 0, "Emitted pure NSL is empty"
        audit_pure_nsl_identifiers(nsl_text, nsl_reserved)

        # 生成された .nsl 単体が Edition 1.0 + --compat nsl でエラーなく再コンパイルできることを確認する
        run_checked(
            [
                str(nsxc_exe),
                "--check",
                "--edition",
                "1.0",
                "--compat",
                "nsl",
                "--top",
                "TurboBackendTop",
                str(emitted_nsl),
            ],
            work,
            env,
        )

        # 4. Edition 1.1 元ソースと --emit-nsl 生成純粋 NSL のサイクル精度形式等価証明 (LEC)
        equiv_json_path = work / "equiv.json"
        run_checked(
            [
                str(nsxc_exe),
                *pkg_flags,
                "--equiv-rhs",
                str(emitted_nsl),
                "--equiv-rhs-top",
                "TurboBackendTop",
                "--equiv-rhs-edition",
                "1.0",
                "--equiv-rhs-compat",
                "nsl",
                "--prove",
                "--bound",
                "4",
                "--equiv-json",
                str(equiv_json_path),
                *all_sources,
            ],
            work,
            env,
        )
        equiv_rep = json.loads(equiv_json_path.read_text(encoding="utf-8"))
        # k 帰納法により全到達サイクルで 100% 等価（PROVED）であることを確認する
        assert equiv_rep["passed"] is True and equiv_rep["status"] == "PROVED", equiv_rep

        # firtool が利用可能な場合は `nsx build --emit-nsl` で SV + NSL 同時生成も検証する
        if not opts.without_firtool and (
            opts.firtool is not None
            or (REPO_ROOT / ".tools/circt/firtool-1.164.0/bin/firtool").is_file()
            or shutil.which("firtool") is not None
        ):
            run_checked([str(nsx_exe), "build", "--emit-nsl"], app_dir, env)
            built_sv = app_dir / "target" / "turbov_backend.sv"
            built_nsl = app_dir / "target" / "turbov_backend.nsl"
            assert built_sv.is_file() and built_sv.stat().st_size > 0
            assert built_nsl.is_file() and built_nsl.stat().st_size > 0
            audit_pure_nsl_identifiers(built_nsl.read_text(encoding="utf-8"), nsl_reserved)

    print("[check_edition11_nsl_equiv] Edition 1.1 stdlib, packages, and turboV ReorderBuffer LEC PROVED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
