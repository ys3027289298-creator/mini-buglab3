#!/usr/bin/env python3
"""
处理器符号审计：用 objdump/nm 证明信号处理器路径内
  1) 没有任何 libc 调用（snprintf/malloc/pthread/... 一律禁止）；
  2) 同步只用 lock 前缀原子指令与 rdtsc，没有锁/分配/格式化；
  3) -O2 热路径上没有栈金丝雀 __stack_chk_fail。
输出两份文件：人类可读报告 + 机器可读 JSON。
用法: python3 -I tools/audit_handler.py <binary> <out_dir>
"""
import json
import os
import re
import subprocess
import sys

# 处理器内允许出现的 call 目标：全部是本模块内的无锁/计时函数
ALLOWED_CALLEES = {"tsc_read", "sigring_reserve", "sigring_commit"}
# 命中即判定非异步信号安全（lock 前缀指令不在此列，单独校验）
FORBIDDEN_TOKENS = (
    "snprintf", "printf", "sprintf", "fprintf", "malloc", "calloc", "realloc",
    "free", "pthread_mutex", "fwrite", "fread", "fopen", "fclose", "strlen",
    "strcpy", "strncpy", "memcpy", "memset", "abort", "exit", "syslog",
    "__stack_chk_fail", "sem_", "dlopen", "getpw", "gethost",
)
HANDLER_SYMBOLS = ["on_signal", "sigring_reserve", "sigring_commit", "tsc_read"]


def objdump_disasm(binary):
    out = subprocess.run(
        ["objdump", "-d", "--no-show-raw-insn", binary],
        capture_output=True, text=True, check=True).stdout
    funcs = {}
    cur = None
    for line in out.splitlines():
        m = re.match(r"^[0-9a-f]+ <([^>]+)>:\s*$", line)
        if m:
            cur = m.group(1)
            funcs[cur] = []
            continue
        if cur:
            funcs[cur].append(line)
            if line.strip().startswith("ret") and len(funcs[cur]) > 2:
                # 函数末尾；保持累积，下一个符号标签会切换 cur
                pass
    return funcs


def slice_func(funcs, name):
    body = []
    for line in funcs.get(name, []):
        body.append(line)
        if line.strip().startswith("ret"):
            break
    return body


def main():
    binary, out_dir = sys.argv[1], sys.argv[2]
    os.makedirs(out_dir, exist_ok=True)
    funcs = objdump_disasm(binary)

    report_lines = []
    findings = {"forbidden_calls": [], "forbidden_tokens": [],
                "missing_lock_insn": [], "missing_rdtsc": [],
                "callees": {}, "canary": []}
    ok = True

    for sym in HANDLER_SYMBOLS:
        if sym not in funcs:
            report_lines.append(f"[FAIL] 符号缺失: {sym}")
            ok = False
            continue
        body = slice_func(funcs, sym)
        text = "\n".join(body)

        # 同时识别 call 与 -O2 尾调用 jmp；带 '+' 的是函数内相对跳转，排除
        callees = sorted({c for c in re.findall(
            r"(?:call|jmp)\w*\s+[0-9a-f]+ <([^>]+)>", text) if "+" not in c})
        findings["callees"][sym] = callees
        bad = [c for c in callees if c not in ALLOWED_CALLEES]
        if bad:
            ok = False
            findings["forbidden_calls"].append({"symbol": sym, "calls": bad})
            report_lines.append(f"[FAIL] {sym} 出现未授权 call: {bad}")
        else:
            report_lines.append(f"[ OK ] {sym} call 目标: {callees or '无'}")

        hits = sorted({t for t in FORBIDDEN_TOKENS
                       if re.search(r"\b" + re.escape(t), text)})
        if hits:
            ok = False
            findings["forbidden_tokens"].append({"symbol": sym, "tokens": hits})
            report_lines.append(f"[FAIL] {sym} 命中禁用符号: {hits}")

        if "__stack_chk_fail" in text:
            ok = False
            findings["canary"].append(sym)
            report_lines.append(f"[FAIL] {sym} 含栈金丝雀（-O2 热路径不应有）")

        if sym in ("on_signal", "sigring_reserve") and "lock " not in text:
            ok = False
            findings["missing_lock_insn"].append(sym)
            report_lines.append(f"[FAIL] {sym} 缺少 lock 前缀原子指令")
        # rdtsc 内联在 tsc_read 里；on_signal 经 call tsc_read 间接使用
        need_rdtsc = sym == "tsc_read" or (
            sym == "on_signal" and "tsc_read" in callees)
        if need_rdtsc and "rdtsc" not in text and sym != "on_signal":
            ok = False
            findings["missing_rdtsc"].append(sym)
            report_lines.append(f"[FAIL] {sym} 缺少 rdtsc")
        if sym == "on_signal" and "tsc_read" not in callees:
            ok = False
            findings["missing_rdtsc"].append(sym)
            report_lines.append(f"[FAIL] {sym} 未调用 tsc_read 取时间戳")

    # 确认原子操作真的被编译成无锁指令而非库调用（libatomic）
    nm = subprocess.run(["nm", "-D", binary], capture_output=True, text=True).stdout
    if re.search(r"U __atomic|U __sync", nm):
        ok = False
        findings["forbidden_calls"].append(
            {"symbol": "<dynamic>", "calls": ["__atomic/__sync 库调用（非无锁）"]})
        report_lines.append("[FAIL] 动态符号中存在 __atomic/__sync 库调用")
    else:
        report_lines.append("[ OK ] 无 libatomic/__sync 动态依赖，原子操作为内联无锁指令")

    header = [
        "信号处理器符号审计报告",
        f"二进制: {os.path.abspath(binary)}",
        f"结论: {'PASS — 处理器路径无锁、无分配、无格式化、无 libc 调用' if ok else 'FAIL'}",
        "允许的 call 目标: " + ", ".join(sorted(ALLOWED_CALLEES)),
        "",
    ]
    text_report = "\n".join(header + report_lines) + "\n"
    with open(os.path.join(out_dir, "handler_symbols.txt"), "w") as f:
        f.write(text_report)
    with open(os.path.join(out_dir, "handler_symbols.json"), "w") as f:
        json.dump({"binary": binary, "pass": ok, **findings}, f,
                  indent=2, ensure_ascii=False)
    print(text_report)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
