#!/usr/bin/env python3
"""锁层级静态成环/拆分契约检查。

运行时成环检查由 test_cfgbench graph 完成（02_lock_hierarchy.json）；
本脚本做源码级契约核对，防止以后新增路径重新引入内层加锁或反向顺序：

  1. cfgchange 的内层无锁核心 cfg_change_apply_locked() 内不得出现
     对 net_mu / store_mu 的 pthread_mutex_lock（拆分契约）；
  2. 外层 cfg_change_apply() 必须先获取 NET 再获取 STORE（固定顺序）；
  3. lockorder 的 *_held 内层体不得包含任何 lock/unlock 调用；
     nest_locked 必须先 lock_ab 再调用 held 内层体；
  4. 头文件/注释中必须写明 _held 前提与层级顺序。

输出 artifacts/measure/02_static_scan.json，违规时退出码 1。
"""
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "artifacts", "measure", "02_static_scan.json")

CHECKS = []


def add(name, ok, detail):
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def extract_function_body(src, sig_regex):
    """按签名正则找到函数，返回 (签名行, 花括号体文本含外层括号)。"""
    m = re.search(sig_regex, src)
    if not m:
        return None, None
    i = src.index("{", m.end())
    depth = 0
    j = i
    while j < len(src):
        if src[j] == "{":
            depth += 1
        elif src[j] == "}":
            depth -= 1
            if depth == 0:
                return src[m.start():i], src[i + 1:j]
        j += 1
    return src[m.start():i], src[i + 1:j]


def strip_comments_and_strings(src):
    out = []
    i, n = 0, len(src)
    while i < n:
        if src[i:i + 2] == "/*":
            k = src.find("*/", i + 2)
            i = n if k < 0 else k + 2
            out.append(" ")
        elif src[i:i + 2] == "//":
            k = src.find("\n", i)
            i = n if k < 0 else k
        elif src[i] == '"':
            i += 1
            while i < n and src[i] != '"':
                if src[i] == "\\":
                    i += 1
                i += 1
            i += 1
            out.append('""')
        else:
            out.append(src[i])
            i += 1
    return "".join(out)


def main():
    cfg_h = read("include/cfgchange.h")
    cfg_c_raw = read("src/cfgchange.c")
    cfg_c = strip_comments_and_strings(cfg_c_raw)
    lo_h = read("include/lockorder.h")
    lo_c_raw = read("src/lockorder.c")
    lo_c = strip_comments_and_strings(lo_c_raw)

    # ---- cfgchange 内层核心不得重锁 net/store ----
    _, locked_body = extract_function_body(
        cfg_c, r"int\s+cfg_change_apply_locked\s*\(")
    add("cfgchange: apply_locked exists", locked_body is not None,
        "src/cfgchange.c")
    if locked_body is not None:
        bad = re.findall(r"pthread_mutex_(?:lock|trylock)\s*\(\s*&?\s*s->(net_mu|store_mu)",
                         locked_body)
        add("cfgchange: _locked core never re-locks net_mu/store_mu",
            not bad, f"forbidden lock refs: {bad}")
        add("cfgchange: _locked core may use only lower LOG lock via sys_lock(LG_NODE_LOG)",
            "LG_NODE_LOG" in locked_body and "LG_NODE_NET" not in locked_body
            and "LG_NODE_STORE" not in locked_body,
            "body references graph nodes" )

    # ---- 外层加锁顺序 NET -> STORE ----
    _, apply_body = extract_function_body(
        cfg_c, r"int\s+cfg_change_apply\s*\(")
    add("cfgchange: apply entry exists", apply_body is not None, "")
    if apply_body is not None:
        pos_net = apply_body.find("LG_NODE_NET")
        pos_store = apply_body.find("LG_NODE_STORE")
        add("cfgchange: acquire order is NET before STORE",
            pos_net >= 0 and pos_store >= 0 and pos_net < pos_store,
            f"first occurrence NET={pos_net} STORE={pos_store}")
        # 释放顺序应为 STORE 先于 NET（逆序）：STORE 的最后一次引用位置更早
        rel_store = apply_body.rfind("LG_NODE_STORE")
        rel_net = apply_body.rfind("LG_NODE_NET")
        add("cfgchange: release order is STORE before NET (LIFO)",
            0 <= rel_store < rel_net, f"last refs STORE={rel_store} NET={rel_net}")

    # ---- 头文件契约写明前提 ----
    add("cfgchange.h: _locked precondition documented in name+comment",
        "前提 PRECONDITION" in cfg_h and "cfg_change_apply_locked" in cfg_h
        and "已按 NET -> STORE" in cfg_h,
        "header carries PRECONDITION block")
    add("lockorder.h: hierarchy order A->B documented",
        "A -> B" in lo_h and "不成环" in lo_h and "_held" in lo_h,
        "lockorder.h documents acyclic A->B and _held contract")

    # ---- lockorder held 内层体无锁调用 ----
    for fn in ("nest_step_ab_held", "nest_step_a_held"):
        _, body = extract_function_body(lo_c, r"void\s+" + fn + r"\s*\(")
        add(f"lockorder: {fn} body contains no lock/unlock",
            body is not None and not re.search(r"pthread_mutex_(?:lock|unlock)", body),
            "split inner core is lock-free")

    _, nest_body = extract_function_body(lo_c, r"void\s+nest_locked\s*\(")
    if nest_body is not None:
        p_lock = nest_body.find("lock_ab")
        p_held = nest_body.find("nest_step_ab_held")
        p_unlock = nest_body.find("unlock_ab")
        add("lockorder: nest_locked = lock_ab -> held body -> unlock_ab",
            0 <= p_lock < p_held < p_unlock,
            f"positions lock={p_lock} held={p_held} unlock={p_unlock}")
        lock_ab_calls = re.findall(r"(?<![A-Za-z0-9_])lock_ab\s*\(", nest_body)
        add("lockorder: nest_locked does NOT call lock_ab a second time (no re-entry)",
            len(lock_ab_calls) == 1,
            f"lock_ab call count={len(lock_ab_calls)}")

    # ---- 反序原语只作为对照存在，且生产路径 cfgchange 不引用 lock_ba ----
    add("lockorder: reverse primitive lock_ba kept as documented contrast only",
        "void lock_ba" in lo_h and "生产变更路径严禁调用" in lo_h, "")
    add("cfgchange production path never uses reverse order lock_ba",
        "lock_ba" not in cfg_c_raw and "lock_ba" not in read("server/cfgserver.c"),
        "no lock_ba reference in cfgchange/server")

    passed = sum(1 for c in CHECKS if c["ok"])
    result = {
        "dataset": "02b_static_hierarchy_scan",
        "tool": "tools/check_hierarchy.py",
        "checks_total": len(CHECKS),
        "checks_passed": passed,
        "all_pass": passed == len(CHECKS),
        "checks": CHECKS,
    }
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=2)
    for c in CHECKS:
        print(("ok   " if c["ok"] else "FAIL ") + c["name"] +
              ("" if c["ok"] or not c["detail"] else f"  -- {c['detail']}"))
    print(f"static scan: {passed}/{len(CHECKS)} passed -> {os.path.relpath(OUT, ROOT)}")
    return 0 if passed == len(CHECKS) else 1


if __name__ == "__main__":
    sys.exit(main())
