#!/usr/bin/env python3
"""
前端：按接口取回验收内容。
用法：
  acceptance/frontend.py runs                     # 列出历次压测
  acceptance/frontend.py results <run_id>         # 取回该轮全部结果
  acceptance/frontend.py results <run_id> --opt O2 --check latency
  acceptance/frontend.py responses <run_id>       # 按接口取回响应行
  acceptance/frontend.py consistency <run_id>     # O0/O2 一致性结论
所有数据经 HTTP 接口取回，不直接读库。
"""
import json
import os
import sys
import urllib.parse
import urllib.request

BASE = os.environ.get("ACCEPT_URL", "http://127.0.0.1:8077")


def get(path, params=None):
    url = BASE + path
    if params:
        url += "?" + urllib.parse.urlencode(
            {k: v for k, v in params.items() if v is not None})
    with urllib.request.urlopen(url, timeout=300) as resp:
        return json.loads(resp.read().decode())


def print_runs():
    for r in get("/runs"):
        print(f"{r['run_id']}  last_write={r['measured_at']}")


def print_results(run_id, opt=None, check=None):
    rows = get("/results", {"run_id": run_id, "opt": opt, "check": check})
    if not rows:
        print("(no rows)"); return
    for r in reversed(rows):
        line = (f"[{r['opt_level']}] {r['check_name']:<9} "
                f"rc={r['exit_code']:<3} verdict={r['verdict']:<4}")
        if r["p99_ns_n16"] is not None:
            line += (f"  p99: n16={r['p99_ns_n16']:.2f}ns "
                     f"n64={r['p99_ns_n64']:.2f}ns "
                     f"n4096={r['p99_ns_n4096']:.2f}ns "
                     f"budget(16/64)={r['budget_ns']:.0f}ns")
        print(line)
        print(f"    desc: {r['check_desc']}  measured_at={r['measured_at']}")


def print_responses(run_id):
    rows = get("/responses", {"run_id": run_id})
    if not rows:
        print("(no responses)"); return
    for r in rows:
        full = r["full_text"]
        shown = "" if full is None else f"  full={full}"
        print(f"[{r['opt_level']}] n={r['n_bytes']:<5} len={r['used_len']:<5} "
              f"fnv64={r['fnv64']} head={r['head']} tail={r['tail']}{shown}")


def print_consistency(run_id):
    data = get("/consistency", {"run_id": run_id})
    diffs, notes = data["diffs"], data.get("notes", [])
    for n in notes:
        print(f"[info] {n['check']}: {n['note']}")
    if not diffs:
        print(f"{run_id}: O0 与 O2 行为一致（verdict/退出码/功能输出/响应内容"
              f"逐行相同，延迟均在预算内）")
        return 0
    print(f"{run_id}: 检出两档差异：")
    for d in diffs:
        print(f"  - {d['check']}: {d['issue']}")
    return 1


def main():
    if len(sys.argv) < 2:
        print(__doc__); sys.exit(2)
    cmd = sys.argv[1]
    if cmd == "runs":
        print_runs()
    elif cmd == "results":
        if len(sys.argv) < 3:
            print("run_id required"); sys.exit(2)
        opt = check = None
        i = 3
        while i < len(sys.argv):
            if sys.argv[i] == "--opt" and i + 1 < len(sys.argv):
                opt = sys.argv[i + 1]; i += 2
            elif sys.argv[i] == "--check" and i + 1 < len(sys.argv):
                check = sys.argv[i + 1]; i += 2
            else:
                i += 1
        print_results(sys.argv[2], opt, check)
    elif cmd == "responses":
        if len(sys.argv) < 3:
            print("run_id required"); sys.exit(2)
        print_responses(sys.argv[2])
    elif cmd == "consistency":
        if len(sys.argv) < 3:
            print("run_id required"); sys.exit(2)
        sys.exit(print_consistency(sys.argv[2]))
    else:
        print(__doc__); sys.exit(2)


if __name__ == "__main__":
    main()
