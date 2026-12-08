#!/usr/bin/env python3
"""验收结果 4：释放与读的日志顺序核对。

独立解析 check_postfree 产出的 JSONL 事件日志（高频/低频各一份），做：
  1. 结构校验：字段齐全、seq 从 1 连续、ts_ns 随 seq 单调不减；
  2. 状态机回放（每个 box 独立）：EMPTY --set(ok)--> LOADED --free--> EMPTY；
     LOADED 下的 get 必须 result=ok；EMPTY（释放后）下的 get 必须 result=null；
     任何 free 之后出现 ok/violation 的 get 即失败；
  3. 低频日志专项：每个 box 必须有 phase=postfree-delayed 的延迟读，
     且与该 box 最近一次 free 的时间戳间隔 >= 2.5s（对应 3s 不重分配等待），
     延迟读结果必须为 null；
  4. 与驱动 summary 对账：日志中 ok/get 的 count 之和 == summary.alive_reads，
     null/get 的 count 之和 == summary.postfree_null，且
     summary.postfree_nonnull == 0、contract_pass == true。

用法: audit_log.py --hf LOG_HF --lf LOG_LF
                   [--summary-hf SUM_HF] [--summary-lf SUM_LF]
                   --out-json R4.json --out-txt R4.txt
退出码：全部核对通过为 0，否则 1。
"""
import argparse
import json
import sys
from datetime import datetime, timezone

REQUIRED_FIELDS = ("seq", "ts_ns", "pid", "tid", "driver", "impl",
                   "box", "phase", "op", "result", "len", "count")
DELAY_GAP_MIN_NS = 2_500_000_000  # 驱动配置 delay=3s，留 0.5s 余量


class Checker:
    def __init__(self):
        self.checks = []
        self.order_table = []

    def add(self, name, ok, detail=""):
        self.checks.append({"name": name, "ok": bool(ok), "detail": detail})

    def audit_file(self, role, path, expect_driver, expect_impl="fixed",
                   summary=None):
        try:
            with open(path, "r", encoding="utf-8") as fh:
                lines = [ln for ln in fh.read().splitlines() if ln.strip()]
        except OSError as exc:
            self.add(f"{role}: 日志可读 {path}", False, str(exc))
            return
        self.add(f"{role}: 日志存在且非空", len(lines) > 0,
                 f"{path} ({len(lines)} 行)")

        events = []
        parse_ok = True
        for ln_no, ln in enumerate(lines, 1):
            try:
                ev = json.loads(ln)
            except json.JSONDecodeError as exc:
                parse_ok = False
                self.add(f"{role}: 第{ln_no}行 JSON 合法", False, str(exc))
                continue
            missing = [k for k in REQUIRED_FIELDS if k not in ev]
            if missing:
                parse_ok = False
                self.add(f"{role}: 第{ln_no}行字段完整", False,
                         f"缺字段 {missing}")
            events.append(ev)
        self.add(f"{role}: 全部事件 JSON/字段合法", parse_ok,
                 f"{len(events)} 条事件")
        if not events:
            return

        # 标签一致性
        labels_ok = all(e.get("driver") == expect_driver and
                        e.get("impl") == expect_impl for e in events)
        self.add(f"{role}: driver/impl 标签一致 "
                 f"({expect_driver}/{expect_impl})", labels_ok,
                 f"首条 driver={events[0].get('driver')} "
                 f"impl={events[0].get('impl')}")

        # seq 连续
        seqs = [e["seq"] for e in events]
        seq_ok = seqs == list(range(1, len(events) + 1))
        self.add(f"{role}: seq 从 1 连续递增", seq_ok,
                 f"min={min(seqs)} max={max(seqs)} n={len(seqs)}")

        # ts 单调不减（与 seq 顺序一致）
        tss = [e["ts_ns"] for e in events]
        ts_ok = all(tss[i] <= tss[i + 1] for i in range(len(tss) - 1))
        self.add(f"{role}: ts_ns 随 seq 单调不减", ts_ok,
                 f"跨度 {(tss[-1] - tss[0]) / 1e9:.3f}s")

        # 按 box 状态机回放 + 顺序表
        boxes = {}
        for ev in events:
            boxes.setdefault(ev["box"], []).append(ev)

        for box, evs in boxes.items():
            state = "EMPTY"
            last_free = None
            first_postfree_get = None
            delayed = None
            replay_ok = True
            problems = []
            alive_count = 0
            null_count = 0
            for ev in evs:
                op, res, phase, cnt = ev["op"], ev["result"], ev["phase"], ev["count"]
                if op == "init":
                    state = "EMPTY"
                elif op == "set":
                    if res == "ok":
                        state = "LOADED"
                    else:
                        state = "EMPTY"
                        replay_ok = False
                        problems.append(f"seq{ev['seq']} set 结果 {res}")
                elif op == "free":
                    state = "EMPTY"
                    last_free = ev
                elif op == "get":
                    if state == "LOADED":
                        alive_count += cnt
                        if res != "ok":
                            replay_ok = False
                            problems.append(
                                f"seq{ev['seq']} 存活态 get 结果 {res}")
                    else:  # EMPTY：已释放或尚未写入
                        null_count += cnt
                        if res != "null":
                            replay_ok = False
                            problems.append(
                                f"seq{ev['seq']} 释放后 get 结果 {res} "
                                f"(phase={phase}) —— 读到了非空内容/未判空")
                            if first_postfree_get is None:
                                first_postfree_get = ev
                        elif first_postfree_get is None and last_free:
                            first_postfree_get = ev
                        if phase == "postfree-delayed":
                            delayed = ev
            self.add(f"{role}: box={box} 状态机回放"
                     f"（释放后所有读必须 null）", replay_ok,
                 "; ".join(problems) if problems else
                 f"{len(evs)} 条事件顺序合法")

            row = {
                "role": role, "box": box,
                "free_seq": last_free["seq"] if last_free else None,
                "free_ts_ns": last_free["ts_ns"] if last_free else None,
                "first_postfree_get_seq":
                    first_postfree_get["seq"] if first_postfree_get else None,
                "first_postfree_get_ts_ns":
                    first_postfree_get["ts_ns"] if first_postfree_get else None,
                "delayed_get_seq": delayed["seq"] if delayed else None,
                "delayed_get_ts_ns": delayed["ts_ns"] if delayed else None,
                "delayed_result": delayed["result"] if delayed else None,
                "delayed_gap_s": None,
            }
            if last_free and delayed:
                gap = delayed["ts_ns"] - last_free["ts_ns"]
                row["delayed_gap_s"] = round(gap / 1e9, 3)
                gap_ok = gap >= DELAY_GAP_MIN_NS and delayed["result"] == "null"
                self.add(f"{role}: box={box} 隔秒延迟读顺序与返回"
                         f"（free→delayed ≥2.5s 且 null）", gap_ok,
                         f"free_seq={last_free['seq']} "
                         f"delayed_seq={delayed['seq']} "
                         f"gap={gap / 1e9:.3f}s result={delayed['result']}")
            elif role == "lf":
                self.add(f"{role}: box={box} 存在 postfree-delayed 事件",
                         False, "低频日志缺少延迟读事件")
            self.order_table.append(row)

            # 与 summary 对账
            if summary is not None:
                sbox = next((b for b in summary.get("boxes", [])
                             if b.get("box") == box), None)
                if sbox is None:
                    self.add(f"{role}: box={box} summary 存在对应箱", False,
                             "summary 中找不到该 box")
                else:
                    recon = (
                        alive_count == sbox["alive_reads"] and
                        null_count == sbox["postfree_null"] and
                        sbox["postfree_nonnull"] == 0 and
                        sbox.get("contract_pass", True)
                    )
                    self.add(
                        f"{role}: box={box} 日志计数与实测 summary 对账",
                        recon,
                        f"日志 ok-get count={alive_count} vs "
                        f"summary alive_reads={sbox['alive_reads']}; "
                        f"日志 null-get count={null_count} vs "
                        f"summary postfree_null={sbox['postfree_null']}; "
                        f"summary postfree_nonnull="
                        f"{sbox['postfree_nonnull']}")

        if summary is not None:
            self.add(f"{role}: summary contract_pass=true",
                     bool(summary.get("contract_pass")),
                     f"contract_pass={summary.get('contract_pass')}")


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--hf", required=True)
    ap.add_argument("--lf", required=True)
    ap.add_argument("--summary-hf")
    ap.add_argument("--summary-lf")
    ap.add_argument("--out-json", required=True)
    ap.add_argument("--out-txt", required=True)
    args = ap.parse_args(argv)

    def load_json_opt(p):
        if not p:
            return None
        with open(p, "r", encoding="utf-8") as fh:
            return json.load(fh)

    chk = Checker()
    chk.audit_file("HF高频", args.hf, "hf", "fixed",
                   load_json_opt(args.summary_hf))
    chk.audit_file("LF低频", args.lf, "lf", "fixed",
                   load_json_opt(args.summary_lf))

    passed = all(c["ok"] for c in chk.checks)
    report = {
        "result_id": "r4_log_order",
        "title": "释放与读的日志顺序核对（高频 + 低频驱动）",
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "pass": passed,
        "check_total": len(chk.checks),
        "check_failed": sum(1 for c in chk.checks if not c["ok"]),
        "order_table": chk.order_table,
        "checks": chk.checks,
    }
    with open(args.out_json, "w", encoding="utf-8") as fh:
        json.dump(report, fh, ensure_ascii=False, indent=2)
        fh.write("\n")

    L = ["=" * 78,
         "结果 4 / R4：释放与读的日志顺序核对（JSONL 独立审计）",
         "=" * 78,
         f"HF 日志: {args.hf}",
         f"LF 日志: {args.lf}",
         "",
         "顺序对照表（seq 即实际调用顺序，ts_ns 为单调时钟）：",
         f"{'driver':<8}{'box':<12}{'freeSeq':>8}{'firstGetSeq':>13}"
         f"{'delaySeq':>10}{'gap(s)':>9}  delayedResult",
         ]
    for r in chk.order_table:
        L.append(
            f"{r['role']:<8}{r['box']:<12}"
            f"{(r['free_seq'] if r['free_seq'] is not None else '-'):>8}"
            f"{(r['first_postfree_get_seq'] if r['first_postfree_get_seq'] is not None else '-'):>13}"
            f"{(r['delayed_get_seq'] if r['delayed_get_seq'] is not None else '-'):>10}"
            f"{(r['delayed_gap_s'] if r['delayed_gap_s'] is not None else '-'):>9}  "
            f"{r['delayed_result'] or '-'}")
    L += ["", "逐项核对："]
    for c in chk.checks:
        L.append(f"  [{'PASS' if c['ok'] else 'FAIL'}] {c['name']}"
                 + (f" —— {c['detail']}" if c["detail"] else ""))
    L += ["",
          "总体结论: " + ("PASS —— 日志中释放/读顺序与实际返回全部对得上，"
                          "释放后读均为 NULL，低频隔秒延迟读同样为 NULL"
                          if passed else
                          "FAIL —— 日志顺序或返回存在对不上的地方"),
          "=" * 78]
    text = "\n".join(L) + "\n"
    with open(args.out_txt, "w", encoding="utf-8") as fh:
        fh.write(text)
    print(text)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
