#!/usr/bin/env python3
"""读取四份 r*.json 结果，生成 artifacts/REPORT.md 总报告。"""
import json
import sys
from datetime import datetime, timezone
import platform
import subprocess


def load(p):
    with open(p, "r", encoding="utf-8") as fh:
        return json.load(fh)


def dash(v):
    return "-" if v is None else v


def main():
    art = sys.argv[1]
    r1 = load(f"{art}/r1_postfree.json")
    r2 = load(f"{art}/r2_content.json")
    r3 = load(f"{art}/r3_read_p99.json")
    r4 = load(f"{art}/r4_log_order.json")

    def badge(ok):
        return "✅ PASS" if ok else "❌ FAIL"

    try:
        gcc = subprocess.run(["gcc", "--version"], capture_output=True,
                             text=True, check=False).stdout.splitlines()[0]
    except Exception:
        gcc = "unknown"

    L = []
    L.append("# dangling 容器重做 —— 四项验收结果总报告")
    L.append("")
    L.append(f"- 生成时间(UTC): {datetime.now(timezone.utc).isoformat()}")
    L.append(f"- 机器: {platform.node()} / {platform.machine()} / "
             f"{platform.system()} {platform.release()}")
    L.append(f"- 编译器: {gcc}")
    L.append(f"- 基线提交(缺陷版): `1d8eef6da641847e22ccd01c2ced2c4db9af30d1`")
    L.append(f"- 修复文件: `include/dangling.h`、`src/dangling.c`、"
             f"`tests/test_dangling.c`")
    L.append("")
    L.append("## 修复内容（两件缺一不可）")
    L.append("")
    L.append("1. **释放后置空**：`box_free()` 在 `free(b->s)` 后立即 "
             "`b->s = NULL; b->n = 0;`，切断悬垂指针。")
    L.append("2. **读前判空**：`box_get()` 先判 `b->s == NULL`，"
             "为空（已释放/未写入）时返回 `NULL`，调用方必须检查返回值。")
    L.append("3. 未释放时 `box_get` 仍返回内部字符串指针，写入/读取路径与"
             "原实现完全一致（R2 逐字节比对 27 个用例）。")
    L.append("")
    L.append("## 四份结果（分开测量）")
    L.append("")
    L.append("| # | 验收项 | 结果 | 明细文件 |")
    L.append("|---|--------|------|----------|")
    L.append(f"| R1 | 释放后读的返回检查（HF/LF 一致，含释放后静默 3s 延迟读；"
             f"ASan/UBSan/TSan） | {badge(r1['pass'])} | "
             f"`r1_postfree.txt` / `.json` |")
    L.append(f"| R2 | 未释放时内容与 HEAD 原版逐字节比对（27 用例） | "
             f"{badge(r2['pass'])} | `r2_content.txt` / `.json` |")
    p99 = r3.get("official_alive_p99_worst_ns")
    L.append(f"| R3 | 单次读 P99 ≤ 25 ns（官方档位 "
             f"{r3.get('official_build')}，最差 P99={p99} ns） | "
             f"{badge(r3['pass'])} | `r3_read_p99.txt` / `.json` |")
    L.append(f"| R4 | 日志顺序核对（seq 连续 + 状态机回放 + LF 3s 间隔 + "
             f"与实测计数对账，{r4['check_total']} 项检查） | "
             f"{badge(r4['pass'])} | `r4_log_order.txt` / `.json`、"
             f"`logs/log_hf.jsonl`、`logs/log_lf.jsonl` |")
    L.append("")
    L.append("## R1 关键数字")
    L.append("")
    for mode in ("hf", "lf"):
        r = r1["fixed_runs"][mode]
        for d in r["boxes"]:
            extra = (f"；延迟读 null={d['delayed_null']} "
                     f"等待 {d['delayed_wait_ns']/1e9:.2f}s"
                     if mode == "lf" else "")
            L.append(f"- fixed {mode.upper()} `{d['box']}`: "
                     f"存活匹配 {d['alive_matches']}/{d['alive_reads']}；"
                     f"释放后读 {d['postfree_reads']} 次，"
                     f"全部 NULL（nonnull={d['postfree_nonnull']}）；"
                     f"立即读 NULL={d['immediate_null']}{extra}")
    L.append("")
    L.append("对照证据（HEAD 原始缺陷实现）：")
    ref_lf = r1["baseline_ref_evidence"]["lf"]["boxes"]
    for b in ref_lf:
        if b.get("postfree_nonnull"):
            if b.get("first_bytes_hex"):
                detail = (f"marker 尾部针脚在释放 3 秒后仍可找到="
                          f"{b['needle_found_delayed']}；"
                          f"首 64 字节 hex=`{b['first_bytes_hex'][:96]}`")
            else:
                detail = ("该箱为 5 字节 'hello'，整串被 tcache 元数据覆盖，"
                          "驱动未对其做残留扫描；但释放后 "
                          f"{b['postfree_nonnull']} 次读全部返回同一悬垂指针")
            L.append(f"- 原始 LF `{b['box']}`: 释放后 `box_get` 仍返回悬垂"
                     f"指针 `{b['dangling_ptr']}`；{detail}")
    L.append(f"- 原始 `tests/test_dangling` 在 ASan 下被捕获 "
             f"`heap-use-after-free`: {r1['baseline_ref_asan_uaf_detected']}")
    L.append("")
    L.append("## R3 分位数（保守上界：rdtsc 区间含计时开销）")
    L.append("")
    L.append("| 编译档位 | 路径 | P50中位(ns) | P99中位(ns) | "
             "P99五轮最差(ns) | P999最差(ns) | 判定 |")
    L.append("|---|---|---:|---:|---:|---:|---|")
    for b in r3["builds"]:
        for pname, p in b["paths"].items():
            L.append(f"| {b['build_label']} | {pname} | "
                     f"{p['p50_ns_median']} | {p['p99_ns_median']} | "
                     f"**{p['p99_ns_worst']}** | {p['p999_ns_worst']} | "
                     f"{'PASS' if p['pass'] else 'FAIL'} |")
    L.append("")
    L.append("## R4 顺序对照（节选自审计）")
    L.append("")
    L.append("| 驱动 | box | free seq | 首个释放后读 seq | "
             "延迟读 seq | free→延迟间隔(s) | 延迟读结果 |")
    L.append("|---|---|---:|---:|---:|---:|---|")
    for row in r4["order_table"]:
        L.append(f"| {row['role']} | {row['box']} | "
                 f"{dash(row['free_seq'])} | "
                 f"{dash(row['first_postfree_get_seq'])} | "
                 f"{dash(row['delayed_get_seq'])} | "
                 f"{dash(row['delayed_gap_s'])} | "
                 f"{dash(row['delayed_result'])} |")
    L.append("")
    L.append("## 复现方式")
    L.append("")
    L.append("```bash")
    L.append("# 一键：重建对照快照、编译全部探针、跑四项测量、生成四份报告")
    L.append("bash verify/run_verify.sh")
    L.append("")
    L.append("# 只跑仓库自带的 dangling 回归测试（三种模式）")
    L.append("make MODE=plain build/plain/test_dangling && ./build/plain/test_dangling")
    L.append("make MODE=asan  build/asan/test_dangling  && "
             "ASAN_OPTIONS=detect_leaks=1 ./build/asan/test_dangling")
    L.append("make MODE=tsan  build/tsan/test_dangling  && "
             "setarch x86_64 -R env TSAN_OPTIONS=halt_on_error=1 "
             "./build/tsan/test_dangling")
    L.append("```")
    L.append("")
    L.append("> 注：仓库是 40 个独立缺陷模块的实验目录，`make MODE=plain run` "
             "会顺序执行全部测试，其中 `test_lockorder` 是刻意的非递归锁"
             "重入自死锁、`test_mreuse`/`test_freestack` 等也会在运行时"
             "触发各自的缺陷现象，整套运行会在 lockorder 处挂起——与本次"
             " dangling 修复无关；本次验收只针对 dangling 容器，"
             "`verify/run_verify.sh` 已自动覆盖其 plain/ASan/TSan 全部模式。")
    L.append("")
    L.append("原始输出与中间 JSON 位于 `artifacts/raw/`；事件日志位于 "
             "`artifacts/logs/`；完整运行日志 `artifacts/run.log`。")
    L.append("")
    L.append("## 场景映射")
    L.append("")
    L.append("- `strbox_t` = 服务端内存中的字符串容器（条目缓存的内存形态）；")
    L.append("- `box_set` = 条目写入（落缓存表/原始条目进存储前的内存副本）；")
    L.append("- `box_get` = 前端按接口的读路径，必须判空；")
    L.append("- `box_free` = 条目释放/失效，必须置空；")
    L.append("- HF/LF 两种驱动分别模拟高频轮询与低频带间隔访问；"
             "LF 中释放后静默 3 秒且不做同尺寸再分配，复现“隔几秒再读就露”。")
    L.append("")
    out = f"{art}/REPORT.md"
    with open(out, "w", encoding="utf-8") as fh:
        fh.write("\n".join(L) + "\n")
    print(f"wrote {out}")
    # 总判定
    overall = r1["pass"] and r2["pass"] and r3["pass"] and r4["pass"]
    print("OVERALL:", "PASS" if overall else "FAIL")
    return 0 if overall else 1


if __name__ == "__main__":
    sys.exit(main())
